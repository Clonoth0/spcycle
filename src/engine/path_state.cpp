#include "engine/path_state.hpp"

static bool persistent_local(Cursor var) {
    return clang_Cursor_getStorageClass(var)==CX_SC_Static || clang_getCursorTLSKind(var)!=CXTLS_None;
}

void PathState::declare_static_owner(Cursor var) {
    // Only the first visit initializes the cell. Do not evaluate dynamic
    // initializers on every call or model thread storage as process storage.
    auto type=clang_getCanonicalType(clang_getCursorType(var));
    auto init=clang_Cursor_getVarDeclInitializer(var);
    auto ctor=expression_call(init);
    bool empty=clang_Cursor_isNull(init) ||
        (ctor.kind==CXCursor_CallExpr && clang_getCursorReferenced(ctor).kind==CXCursor_Constructor &&
         (clang_Cursor_getNumArguments(ctor)==0 ||
          (clang_Cursor_getNumArguments(ctor)==1 &&
           expression_call(clang_Cursor_getArgument(ctor,0)).kind==CXCursor_CXXNullPtrLiteralExpr)));
    if (pointer_kind(type)!="shared_ptr" || !empty || clang_getCursorTLSKind(var)!=CXTLS_None ||
        !clang_Location_isFromMainFile(clang_getCursorLocation(var)) ||
        !clang_Cursor_isNull(clang_getSpecializedCursorTemplate(clang_getCursorSemanticParent(var))))
        throw std::runtime_error("unsupported static local ownership on line "+std::to_string(position(var,true)));
    static_owners.try_emplace(slot_id(var));
}

void PathState::statement(Cursor stmt) {
    if(sig_state.signals) {
        auto c=expression_call(stmt);
        if(c.kind==CXCursor_CStyleCastExpr && clang_getCursorType(c).kind==CXType_Void &&
           children(c).size()==1 && expression_call(children(c).front()).kind==CXCursor_IntegerLiteral) return;
    }
    if (bt_state.bt_impl) spd_state.protocol_line=position(stmt,true);
    if (spd_state.spdlog_protocol) { spd_state.protocol_line=position(stmt,true); if (spdlog_statement(stmt)) return; }
    if (stmt.kind == CXCursor_UnexposedExpr) {
        auto parts = children(stmt);
        if (parts.size() == 1) {
            statement(parts.front());
            return;
        }
    }
    if (!sig_state.signals && callback_statement(stmt)) return;
    if (!containers.empty() && container_statement(stmt)) return;
    if(store_scalar_borrow(stmt)) return;
    if(sig_state.signals && signal_statement(stmt)) return;
    if (smt && update_scalar(stmt)) return;
    if (smt && clang_isExpression(stmt.kind) && integer_type(stmt)) {
        auto term=smt->translate(stmt,scalars,call_results);
        if (term) { checked(*term); return; }
    }
    if (stmt.kind == CXCursor_DeclStmt || stmt.kind == CXCursor_VarDecl) {
        for (auto var : stmt.kind == CXCursor_VarDecl ? Children{stmt} : children(stmt)) {
            // A type alias creates no storage. The declaration using it is
            // classified separately by its canonical type.
            if (var.kind==CXCursor_TypeAliasDecl || var.kind==CXCursor_TypedefDecl) continue;
            if (var.kind != CXCursor_VarDecl)
                throw std::runtime_error("expected local shared_ptr");
            auto init = clang_Cursor_getVarDeclInitializer(var);
            if (persistent_local(var)) {
                declare_static_owner(var);
                continue;
            }
            if (!sig_state.signals && callback_declaration(var)) continue;
            if (bt_state.bt_impl && bt_method(expression_call(init),"Blackboard","getAnyLocked")) {
                lock_entry(var,expression_call(init)); continue;
            }
            auto type=clang_getCanonicalType(clang_getCursorType(var));
            if (container_kind(type)!=ContainerKind::Other) {
                declare_container(var,init);
                continue;
            }
            if (smt && type.kind==CXType_LValueReference && integer_type(clang_getPointeeType(type))) {
                auto actual=expression_call(init);
                auto cell=scalar_cell(slot_id(clang_getCursorReferenced(actual)));
                if (actual.kind!=CXCursor_DeclRefExpr || !scalars.count(cell) ||
                    clang_getCanonicalType(clang_getCursorType(actual)).kind!=clang_getCanonicalType(clang_getPointeeType(type)).kind)
                    throw std::runtime_error("unsupported scalar reference initializer");
                auto id=slot_id(var);
                scalar_cells.insert(id);
                scalar_aliases.emplace(id,cell);
                scalars.insert_or_assign(id,scalars.at(cell));
                continue;
            }
            if (type.kind==CXType_Pointer && !clang_Cursor_isNull(init)) {
                auto raw=expression_call(init);
                if (raw.kind==CXCursor_CXXNullPtrLiteralExpr || clang_getCursorUnaryOperatorKind(raw)==CXUnaryOperator_AddrOf ||
                    (std_call(raw,"get") && pointer_kind(expression_call(method_base(raw)))=="shared_ptr") ||
                    (raw.kind==CXCursor_DeclRefExpr && raw_addresses.count(slot_id(clang_getCursorReferenced(raw))))) {
                    raw_addresses[slot_id(var)]=raw_pointer(init,locals);
                    continue;
                }
            }
            if (type.kind==CXType_Bool && !clang_Cursor_isNull(init)) {
                auto test=expression_call(init);
                bool negate=false;
                while (clang_getCursorUnaryOperatorKind(test)==CXUnaryOperator_LNot) {
                    negate=!negate;
                    test=expression_call(children(test).at(0));
                }
                auto comparison=observer_comparison(test);
                if (comparison || std_call(test,"expired") || std_call(test,"operator bool")) {
                    if(sig_state.signals && std_call(test,"expired")) signal_expiry(test);
                    bool value=negate != (comparison ? *comparison : predicate(test).flipped);
                    bool_snapshots[slot_id(var)]=value;
                    if (spd_state.spdlog_protocol && std_call(test,"expired")) {
                        auto label=name(var);
                        if (label=="expired") visit_expiry(test,"pool_expired_at_release");
                        if (label=="retained") visit_expiry(test,"queued_logger_alive",true);
                        if (label=="released_after_drain") visit_expiry(test,label);
                    }
                    if (smt) scalar_store(slot_id(var),smt->boolean(value));
                    continue;
                }
            }
            if (spd_state.spdlog_protocol) {
                auto category=pointer_kind(type);
                if (category=="basic_ostringstream" || category=="basic_istringstream" || category=="basic_string" || category=="promise" || category=="future") continue;
                if (integer_type(type) && name(expression_call(init))=="load") {
                    if (name(var)=="stopped_at_release")
                        spd_state.protocol_metrics["worker_stopped_at_release"]=spd_state.protocol_metrics["stop_callbacks"];
                    // This scalar is only printed by the reviewed reporting footer.
                    invalidate_scalar(slot_id(var));
                    continue;
                }
            }
            if (smt && integer_type(type)) {
                auto id = slot_id(var);
                scalar_cells.insert(id);
                scalars.erase(id);
                if (!clang_Cursor_isNull(init)) {
                    if (contains_call(init) && !smt->translate(init,scalars,call_results) &&
                        (observation(init) || opaque_nonowner_expression(init))) continue;
                    scalar_store(id,assigned_value(init));
                }
                continue;
            }
            if (type.kind==CXType_RValueReference && (pointer_kind(clang_getPointeeType(type))=="shared_ptr" ||
                                                      pointer_kind(clang_getPointeeType(type))=="weak_ptr")) {
                bind_owner(slot_id(var),type,init);
                continue;
            }
            auto target=type.kind==CXType_LValueReference ? clang_getPointeeType(type) : type;
            auto call=expression_call(init);
            auto record=clang_getTypeDeclaration(target);
            if (name(record)=="Tree" && name(clang_getCursorSemanticParent(record))=="BT") {
                if (type.kind==CXType_LValueReference)
                    throw std::runtime_error("Tree reference alias is unsupported");
                locals[slot_id(var)]=tree_value(call);
                trees.insert(slot_id(var));
                continue;
            }
            if (pointer_kind(target)=="weak_ptr" || pointer_kind(target)=="shared_ptr") {
                bind_owner(slot_id(var),type,init);
                continue;
            }
            if (observation(init)) continue;
            if (!(passive(init) || (clang_Cursor_isNull(init) && target.kind>=CXType_Bool &&
                                           target.kind<=CXType_LongDouble) || opaque_nonowner_expression(init)))
                throw std::runtime_error("unmodeled non-owner initializer for "+name(var)+
                                         " on line "+std::to_string(position(var,true)));

        }
        return;
    }
    auto callee = clang_getCursorReferenced(stmt);
    const auto op = name(callee);
    if (bt_method(stmt,"Tree","operator=") && clang_Cursor_getNumArguments(stmt)==2) {
        auto lhs=clang_getCursorReferenced(expression_call(clang_Cursor_getArgument(stmt,0)));
        auto id=slot_id(lhs);
        if (!trees.count(id)) throw std::runtime_error("unknown Tree assignment target");
        locals.at(id)=tree_value(clang_Cursor_getArgument(stmt,1));
        return;
    }
    if (bt_method(stmt,"Blackboard","set") || bt_method(stmt,"Blackboard","unset")) {board_store(stmt);return;}
    if (bt_method(stmt,"Blackboard","get") && clang_Cursor_getNumArguments(stmt)==2 &&
        pointer_kind(clang_Cursor_getArgument(stmt,1))=="shared_ptr") {board_get(stmt,true);return;}
    if (std_call(stmt,"lock") && pointer_kind(stmt)=="shared_ptr") {
        lock_weak(stmt); // discarded strong temporary ends with this full-expression
        return;
    }
    if (op!="operator=" && op!="reset" && opaque_nonowner_expression(stmt)) return;
    const bool reset = op == "reset" && clang_Cursor_getNumArguments(stmt) == 0;
    if (stmt.kind != CXCursor_CallExpr || !in_std(callee) || (!reset && op != "operator="))
        throw std::runtime_error("unsupported statement " + op + " on line " + std::to_string(position(stmt,true)));
    auto parts = children(stmt);
    Value rhs = reset ? Value{} : consume(parts.back(),callee,locals);
    write(location(parts.at(0), locals), rhs, stmt);
}

void PathState::release() {
    std::map<OwnerGroup, size_t> incoming;
    for (const auto& [obj, fields] : graph) {
        incoming.try_emplace(obj, 0);
        for (const auto& [field, edges] : fields)
            for (const auto& edge : edges) ++incoming[edge.target];
    }
    for (const auto& [slot, obj] : locals) if (obj.group) ++incoming[*obj.group];
    for (const auto& [slot, obj] : static_owners) if (obj.group) ++incoming[*obj.group];
    for (const auto& [site, targets] : escaped)
        for (const auto& target : targets) ++incoming[target];
    std::set<OwnerGroup> held;
    callback_roots(held);
    container_roots(held);
    for (const auto& obj:held) ++incoming[obj];
    for (const auto& obj : outer_roots) ++incoming[obj];
    for (const auto& [key,slot]:cache_state.cache_slots) {
        const auto& effect=cache_state.cache_effects.at(key.site);
        if (effect.strong && effect.storage!=CacheStorage::Member && slot.value.group) ++incoming[*slot.value.group];
    }
    for (const auto& obj : temporary_owners) ++incoming[obj];
    if (returned.group) ++incoming[*returned.group];
    enum class Stage { Begin, Drain, Join };
    struct Disposal { OwnerGroup object; Stage stage; };
    std::vector<Disposal> pending;
    for (const auto& [obj, count] : incoming)
        if (!count) pending.push_back({obj,Stage::Begin});
    auto decrement=[&](const OwnerGroup& target) {
        if (--incoming.at(target)==0) pending.push_back({target,Stage::Begin});
    };
    while (!pending.empty()) {
        auto [obj,stage]=pending.back();
        pending.pop_back();
        if (!graph.count(obj) || (stage==Stage::Begin && incoming.at(obj)!=0)) continue;
        if (spd_state.pools.count(obj)) {
            if (stage==Stage::Begin) {
                if (spd_state.gated_pools.count(obj)) throw std::runtime_error("pool destruction would join a blocked worker");
                protocol_event(obj,"enqueue_terminate");
                stage=Stage::Drain;
            }
            if (stage==Stage::Drain) {
                CacheDeltas deltas;
                if (auto message=drain_message(obj,&deltas)) {
                    pending.push_back({obj,Stage::Drain});
                    for (auto& [target,delta]:deltas) if (delta>0) ++incoming.at(target);
                    for (auto& [target,delta]:deltas) if (delta<0) decrement(target);
                    decrement(*message);
                    continue;
                }
                protocol_event(obj,"worker_exit");
                pending.push_back({obj,Stage::Join});
                auto& fields=graph.at(obj);
                auto captured=fields.find("on_thread_stop.capture");
                if (captured!=fields.end()) {
                    ++spd_state.protocol_metrics["stop_callbacks"];
                    protocol_event(obj,"stop_callback");
                    for (auto& edge:captured->second) decrement(edge.target);
                    fields.erase(captured);
                    protocol_event(obj,"release_callback_capture");
                }
                for (auto key:cache_teardown_order(CacheStorage::ThreadLocal,obj.instance)) {
                    auto old=clear_cache(key,"worker_thread_exit");
                    if (old.group) decrement(*old.group);
                }
                continue;
            }
            protocol_event(obj,"join_returned");
            for (auto key:cache_teardown_order(CacheStorage::Member,obj.instance))
                clear_cache(key,"member_destruction"); // the actual field edge is released below
            protocol_event(obj,"release_members","threads_, q_");
        }
        for (const auto& [field, edges] : graph.at(obj))
            for (const auto& edge : edges) decrement(edge.target);
        signal_moment("dispose",obj.instance,sig_state.signal_site);
        if(sig_state.signals && sig_state.signals->snapshots)
            sig_state.signal_disposals.push_back(json_output::obj({{"instance",std::to_string(obj.instance)},{"line",std::to_string(sig_state.signal_site)}}));
        graph.erase(obj);
        field_values.erase(obj);
        bt_state.board_entries.erase(obj);
        parents.erase(obj);
        key_types.erase(obj);

    }
}

void PathState::report(const std::string& event,unsigned line, std::map<std::string, std::string>& witnesses,
            Diagnostics& diagnostics,RecoveryChecks& checks,JointRepair* repair,bool structural) const {
    OwnershipGraph view(graph);
    auto input=input_model();
    auto roots=persistent_roots();
    checks.observe(event,line,view,allocated,locals,static_owners,returned,return_site,roots,escaped,diagnostics,
                   input,variant);
    if (!structural && !repair && !variant) return;
    std::set<OwnerGroup> rooted;
    std::vector<OwnerGroup> pending;
    for (const auto& [slot, obj] : locals) if (obj.group) pending.push_back(*obj.group);
    for (const auto& [slot, obj] : static_owners) if (obj.group) pending.push_back(*obj.group);
    pending.insert(pending.end(), roots.begin(), roots.end());
    if (returned.group) pending.push_back(*returned.group);
    while (!pending.empty()) {
        auto obj = pending.back();
        pending.pop_back();
        if (!rooted.insert(obj).second) continue;
        for (const auto& [field, edges] : graph.at(obj))
            for (const auto& edge : edges) pending.push_back(edge.target);
    }
    if (repair) repair->observe(view,rooted,!escaped.empty(),event,line,input);
    if (variant) for (const auto& core:view.cores) {
        if (variant->all || !rooted.count(view.nodes[core.front()]))
            variant->fail("residual_cycle","cycle_scope",line,input,"strong cycle at "+event);
    }
    if (!structural) return;
    std::set<OwnerGroup> maybe_external;
    for (const auto& [site, targets] : escaped)
        pending.insert(pending.end(), targets.begin(), targets.end());
    while (!pending.empty()) {
        auto obj = pending.back(); pending.pop_back();
        if (!maybe_external.insert(obj).second) continue;
        for (const auto& [field, edges] : graph.at(obj))
            for (const auto& edge : edges) pending.push_back(edge.target);
    }
    diagnostics.collect(line, view, rooted, guards, guard_names, integer_inputs,
                        smt ? &smt_path.witness : nullptr, smt ? smt->conditions(smt_path) : std::vector<std::string>{},
                        locals, static_owners, returned, roots, escaped, maybe_external);
    std::map<OwnerGroup, int> color;
    std::vector<OwnerGroup> stack;
    std::vector<Edge> path;

    auto visit = [&](auto&& self, const OwnerGroup& obj) -> void {
        color[obj] = 1;
        stack.push_back(obj);
        for (const auto& [field, edges] : graph.at(obj)) for (const auto& e : edges) {
            path.push_back(e);
            if (color[e.target] == 0) self(self, e.target);
            else if (color[e.target] == 1) {
                size_t start = 0;
                while (stack[start] < e.target || e.target < stack[start]) ++start;
                bool possible = maybe_external.count(obj);
                std::ostringstream message;
                message << (possible ? "possible" : "strong") << " cycle";
                for (size_t i = start; i < path.size(); ++i)
                    message << " -> " << path[i].field << "@" << path[i].line;
                message << " boundary@" << line
                        << (rooted.count(obj) ? " externally-held" : maybe_external.count(obj) ? " unknown-external" : " retained");
                // Keep one feasible condition assignment for each diagnostic.
                std::ostringstream evidence;
                for (const auto& [id, truth] : guards)
                    evidence << " " << guard_names.at(id) << "=" << (truth ? "true" : "false");
                for (size_t i = start; i < path.size(); ++i)
                    for (unsigned line : path[i].calls) evidence << " call@" << line;
                witnesses.emplace(message.str(), evidence.str());
            }
            path.pop_back();
        }
        stack.pop_back();
        color[obj] = 2;
    };
    for (const auto& [obj, fields] : graph) if (!color[obj]) visit(visit,obj);
}

std::vector<PathState> PathState::constrain(Cursor expr, bool truth, size_t& queries, Clock::time_point deadline) const {
    ++queries;
    if (Clock::now() >= deadline) throw PathLimit(smt ? "analysis_timeout" : "solver_timeout");
    PathState next=*this;
    auto scalar=constraint_backend(smt!=nullptr).assume(next,expr,truth,deadline);
    if (scalar) {
        if (*scalar) return {std::move(next)};
        return {};
    }
    expr=expression_call(expr);
    auto parts=children(expr);
    auto op=clang_getCursorBinaryOperatorKind(expr);
    if (clang_getCursorUnaryOperatorKind(expr)==CXUnaryOperator_LNot && parts.size()==1)
        return constrain(parts[0],!truth,queries,deadline);
    if ((op==CXBinaryOperator_LAnd || op==CXBinaryOperator_LOr) && parts.size()==2) {
        const bool proceed=op==CXBinaryOperator_LAnd;
        std::vector<PathState> out;
        if (truth!=proceed) out=constrain(parts[0],!proceed,queries,deadline);
        for (auto& lhs : constrain(parts[0],proceed,queries,deadline)) {
            auto rhs=lhs.constrain(parts[1],truth,queries,deadline);
            out.insert(out.end(),rhs.begin(),rhs.end());
        }
        return out;
    }
    auto fn=clang_getCursorReferenced(expr);
    if (expr.kind==CXCursor_CallExpr && in_std(fn) &&
        (name(fn)=="operator==" || name(fn)=="operator!=") &&
        clang_Cursor_getNumArguments(expr)==2) {
        auto a=clang_Cursor_getArgument(expr,0), b=clang_Cursor_getArgument(expr,1);
        if (pointer_kind(a)=="shared_ptr" || pointer_kind(b)=="shared_ptr") {
            auto ptr=[&](Cursor c){return pointer_kind(c)=="shared_ptr" ? next.observe_handle(c,next.locals,next.context).stored : next.raw_pointer(c,next.locals);};
            bool equal=ptr(a)==ptr(b);
            if ((name(fn)=="operator==" ? equal : !equal)==truth) return {next};
            return {};
        }
    }
    if (auto result=next.observer_comparison(expr)) {
        if (*result==truth) return {next};
        return {};
    }
    if ((op==CXBinaryOperator_EQ || op==CXBinaryOperator_NE) && parts.size()==2 &&
        clang_getCanonicalType(clang_getCursorType(parts.front())).kind==CXType_Pointer) {
        bool equal=next.raw_pointer(parts[0],next.locals)==next.raw_pointer(parts[1],next.locals);
        if ((op==CXBinaryOperator_EQ ? equal : !equal)==truth) return {next};
        return {};
    }
    auto test = next.predicate(expr);
    if (smt && test.parameter) throw std::runtime_error("unsupported SMT predicate");
    if (next.assume(test,truth)) return {next};
    return {};
}

void PathState::opaque_call(Cursor call) {
    if (mentions_callback(call)) throw std::runtime_error("opaque callback escape on line "+std::to_string(position(call,true)));
    if (!containers.empty() && mentions_container(call)) throw std::runtime_error("opaque container escape on line "+std::to_string(position(call,true)));
    escape_tree_operands(call,position(call));
    auto& targets = escaped[position(call)];
    std::vector<OwnerGroup> pending;
    for (int i=0; i<clang_Cursor_getNumArguments(call); ++i) {
        auto arg = clang_Cursor_getArgument(call, i);
        if (smt) {
            auto fn=clang_getCursorReferenced(call);
            auto param=clang_Cursor_getArgument(fn,i);
            auto t=clang_getCanonicalType(clang_getCursorType(param));
            if (t.kind==CXType_Pointer || (t.kind==CXType_LValueReference && !clang_isConstQualifiedType(clang_getPointeeType(t)))) {
                auto invalidate=[&](auto& visit,Cursor c)->void {
                    if (c.kind==CXCursor_DeclRefExpr) {
                        invalidate_scalar(slot_id(clang_getCursorReferenced(c)));
                    }
                    for (auto part : children(c)) visit(visit,part);
                };
                invalidate(invalidate,arg);
            }
        }
        auto kind=pointer_kind(arg);
        if (kind!="shared_ptr" && kind!="weak_ptr") continue;
        auto value=eval(arg,locals,context);
        // An unknown callee can keep a copy, or lock a currently live observer.
        if (value.group && graph.count(*value.group)) pending.push_back(*value.group);
        // A foreign stored pointer also gives the callee access to owning
        // fields there. The alias alone does not keep that allocation alive.
        if (value.stored && (kind=="shared_ptr" || (value.group && graph.count(*value.group)))) {
            auto holder=graph.find(value.stored->allocation);
            if (holder!=graph.end())
                for (const auto& [field,edges] : holder->second)
                    for (const auto& edge : edges) pending.push_back(edge.target);
        }
    }
    // The callee may copy any currently reachable owner, even if a later
    // statement severs its incoming field.
    std::set<OwnerGroup> seen;
    while (!pending.empty()) {
        auto obj = pending.back(); pending.pop_back();
        if (!seen.insert(obj).second) continue;
        targets.insert(obj);
        for (const auto& [field, edges] : graph.at(obj))
            for (const auto& edge : edges) pending.push_back(edge.target);
    }
}

void PathState::transfer_return(Cursor stmt) {
    return_site=position(stmt);
    auto value = children(stmt);
    if(sig_state.signals) signals2_model::walk(stmt,[&](Cursor c){
        if(c.kind==CXCursor_CallExpr && sig_state.signals->deadlines.count(position(c))) signal_expiry(c);
    });
    if (variant && cleanup_sample && !bool_snapshots.at(*cleanup_sample))
        variant->fail("released_before_cleanup","returned_expiry",position(stmt,true),input_model(),
                      "expiry observation returned false before Blackboard cleanup");
    if (bt_state.bt_impl && !value.empty()) {
        auto call=expression_call(value.front());
        if (std_call(call,"expired")) {
            auto watched=eval(method_base(call),locals,context);
            if (!watched.group) throw std::runtime_error("Blackboard release observer did not match a control block");
            bool expired=!graph.count(*watched.group);
            check_observer("released_at_return",expired,call,watched,clang_getNullCursor());
            if (!expired) for (const auto& [key,slot]:cache_state.cache_slots) {
                const auto& e=cache_state.cache_effects.at(key.site);
                if (e.strong && slot.value.group && slot.value.group->instance==watched.group->instance) cache_holders.insert(field_id(e.declaration));
            }
            board_observer=std::make_pair(position(call,true),watched.group->instance);
            bt_state.board_return=int(expired);
            if (smt) scalar_return=smt->boolean(expired).ctx().bv_val(*bt_state.board_return,32);
            return;
        }
        auto constant=clang_Cursor_Evaluate(value.front());
        if (constant) {
            if (clang_EvalResult_getKind(constant)==CXEval_Int) bt_state.board_return=clang_EvalResult_getAsInt(constant);
            clang_EvalResult_dispose(constant);
            if (bt_state.board_return && !smt) return;
        }
    }
    if (smt && !value.empty() && integer_type(value.front())) {
        scalar_return = assigned_value(value.front());
        return;
    }
    if (!value.empty() && (pointer_kind(value.front())=="shared_ptr" || !passive(value.front()))) {
        // Evaluate conversions and moves, but only a strong value returned
        // by value adds a root. A reference still denotes the original slot.
        auto result=eval(value.front(),locals,context);
        auto type=clang_getCanonicalType(clang_getCursorResultType(entry_function));
        if (call_lines.empty() && type.kind!=CXType_LValueReference && type.kind!=CXType_RValueReference &&
            pointer_kind(value.front())=="shared_ptr")
            returned=result;
    }
}

void PathState::apply_exit(const PathState& output, const Writebacks& writes, Cursor call) {
    for (auto id:writes.receivers) {
        for (auto it=callback_registrations.begin();it!=callback_registrations.end();) {
            if (it->second.receiver==id) it=callback_registrations.erase(it);
            else ++it;
        }
        for (const auto& reg:output.callback_registrations)
            if (reg.second.receiver==id) callback_registrations.insert(reg);
    }
    next_subscription=std::max(next_subscription,output.next_subscription);
    for (auto id:writes.functions) callbacks.at(id)=output.callbacks.at(id);
    for (auto id:writes.sequences) callback_sequences.at(id)=output.callback_sequences.at(id);
    events=output.events;
    graph = output.graph;
    static_owners = output.static_owners;
    field_values=output.field_values;
    scalar_borrows=output.scalar_borrows;
    parents=output.parents;
    key_types=output.key_types;
    allocated = output.allocated;
    smt_path = output.smt_path;
    if (smt && integer_type(call)) {
        if (!output.scalar_return) throw std::runtime_error("missing integer return value");
        call_results.insert_or_assign(position(call),*output.scalar_return);
    }
    guards = output.guards;
    guard_names = output.guard_names;
    escaped = output.escaped;
    for (const auto& [formal,actual] : writes.scalars) {
        auto it=output.scalars.find(formal);
        if (it!=output.scalars.end()) replace_scalar(actual,it->second);
        else invalidate_scalar(actual);
    }
    for (const auto& [formal, actual] : writes.owners)
        write({actual,{},clang_getNullCursor()},output.locals.at(formal),call);
    release();
}

void PathState::drop(unsigned id) {
    drop_subscription_local(id);
    ++generations[id];
    callbacks.erase(id);
    callback_sequences.erase(id);
    range_sources.erase(id);
    forwarded_cells.erase(id);
    callback_slots.erase(id);
    drop_container(id);
    if (auto record=member_sequences.find(id);record!=member_sequences.end()) {
        for (const auto& item:record->second) {
            drop_container(item.second);
            callback_sequences.erase(item.second);
        }
        member_sequences.erase(record);
    }
    scalar_aliases.erase(id);
    scalars.erase(id);
    scalar_cells.erase(id);
    trees.erase(id);
    if (auto it=bt_state.locked_views.find(id);it!=bt_state.locked_views.end()) {
        if (it->second && !graph.count(it->second->allocation)) throw std::runtime_error("dangling Blackboard lock at unlock");
        bt_state.locked_views.erase(it);
    }
    for(auto& [field,borrow]:scalar_borrows)
        if(borrow.cell==id && borrow.frame==context) borrow.alive=false;
    sig_state.local_signals.erase(id);
    sig_state.connections.erase(id);
    raw_addresses.erase(id);
    bool_snapshots.erase(id);
    weak_handles.erase(id);
    locals.erase(id);
    references.erase(id);
    bool_arguments.erase(id);
}

bool PathState::store_scalar_borrow(Cursor stmt) {
    if (clang_getCursorBinaryOperatorKind(stmt)!=CXBinaryOperator_Assign) return false;
    auto operands=children(stmt);
    if (operands.size()!=2) return false;
    auto lhs=expression_call(operands[0]),rhs=expression_call(operands[1]);
    if (lhs.kind!=CXCursor_MemberRefExpr || clang_getCanonicalType(clang_getPointeeType(clang_getCursorType(lhs))).kind!=CXType_Int)
        return false;
    auto slot=location(lhs,locals);
    auto key=std::make_pair(*slot.owner,slot_key(slot));
    if (rhs.kind==CXCursor_CXXNullPtrLiteralExpr) {scalar_borrows.erase(key);return true;}
    if (clang_getCursorUnaryOperatorKind(rhs)!=CXUnaryOperator_AddrOf) return false;
    auto operand=expression_call(children(rhs).at(0));
    unsigned cell=scalar_cell(slot_id(clang_getCursorReferenced(operand)));
    if (operand.kind!=CXCursor_DeclRefExpr || !scalar_cells.count(cell) || !scalars.count(cell) ||
        scalar_aliases.count(slot_id(clang_getCursorReferenced(operand))))
        throw std::runtime_error("unresolved address of local scalar on line "+std::to_string(position(stmt,true)));
    scalar_borrows.insert_or_assign(key,ScalarBorrow{cell,context,true});
    return true;
}

unsigned PathState::borrowed_cell(Location field,Cursor site) const {
    auto it=scalar_borrows.find({*field.owner,slot_key(field)});
    if(it==scalar_borrows.end() || !it->second.alive || it->second.frame!=context || !scalars.count(it->second.cell))
        throw std::runtime_error("unresolved or expired scalar borrow on line "+std::to_string(position(site,true)));
    return it->second.cell;
}

bool PathState::update_scalar(Cursor c) {
    auto parts = children(c);
    if (parts.empty() || !integer_type(c)) return false;
    auto op = clang_getCursorBinaryOperatorKind(c);
    auto unary = clang_getCursorUnaryOperatorKind(c);
    bool inc = unary == CXUnaryOperator_PreInc || unary == CXUnaryOperator_PostInc;
    bool dec = unary == CXUnaryOperator_PreDec || unary == CXUnaryOperator_PostDec;
    if (!inc && !dec && op != CXBinaryOperator_Assign && c.kind != CXCursor_CompoundAssignOperator) return false;
    auto lhs = expression_call(parts.front());
    auto decl = clang_getCursorReferenced(lhs);
    auto id = slot_id(decl);
    bool indirect=clang_getCursorUnaryOperatorKind(lhs)==CXUnaryOperator_Deref;
    if(indirect) {
        auto member=expression_call(children(lhs).at(0));
        if(member.kind!=CXCursor_MemberRefExpr) throw std::runtime_error("unsupported indirect scalar store");
        id=borrowed_cell(location(member,locals),c);
    } else if (lhs.kind != CXCursor_DeclRefExpr || !scalar_cells.count(id))
        throw std::runtime_error("unsupported integer assignment target on line " + std::to_string(position(c,true)));
    if (op == CXBinaryOperator_Assign) {
        scalar_store(id,assigned_value(parts.at(1)));
        return true;
    }
    auto type = *integer_type(lhs);
    // The supported Clang targets use a 32-bit int. Small integers promote to int.
    IntegerType left = type.bits < 32 ? IntegerType{32,true} : type;
    auto right = inc || dec ? IntegerType{32,true} : integer_type(parts.at(1)).value_or(IntegerType{0,false});
    if (!right.bits || type.boolean()) throw std::runtime_error("unsupported scalar update");
    IntegerType promoted = right.bits < 32 ? IntegerType{32,true} : right;
    bool shift = op == CXBinaryOperator_ShlAssign || op == CXBinaryOperator_ShrAssign;
    auto common = left;
    if (!shift) {
        if (promoted.bits > left.bits) common = promoted;
        if (promoted.bits == left.bits) common.is_signed = left.is_signed && promoted.is_signed;
    }
    auto a = convert_integer(indirect?scalars.at(id):scalar_value(lhs),type,common);
    auto b = inc || dec ? a.ctx().bv_val(1,32) : scalar_value(parts.at(1));
    auto rhs_type = shift ? promoted : common;
    b = convert_integer(b,right,rhs_type);
    if (inc) op = CXBinaryOperator_Add;
    else if (dec) op = CXBinaryOperator_Sub;
    else {
        switch (op) {
        case CXBinaryOperator_AddAssign: op=CXBinaryOperator_Add; break;
        case CXBinaryOperator_SubAssign: op=CXBinaryOperator_Sub; break;
        case CXBinaryOperator_MulAssign: op=CXBinaryOperator_Mul; break;
        case CXBinaryOperator_DivAssign: op=CXBinaryOperator_Div; break;
        case CXBinaryOperator_RemAssign: op=CXBinaryOperator_Rem; break;
        case CXBinaryOperator_ShlAssign: op=CXBinaryOperator_Shl; break;
        case CXBinaryOperator_ShrAssign: op=CXBinaryOperator_Shr; break;
        case CXBinaryOperator_AndAssign: op=CXBinaryOperator_And; break;
        case CXBinaryOperator_OrAssign: op=CXBinaryOperator_Or; break;
        case CXBinaryOperator_XorAssign: op=CXBinaryOperator_Xor; break;
        default: throw std::runtime_error("unsupported compound assignment");
        }
    }
    auto value = binary_integer(op,{a,{}},{b,{}},common,rhs_type,position(c,true));
    scalar_store(id,convert_integer(checked(*value),common,type));
    return true;
}

// Evaluate the receiver even if only the boolean result is observed. It may
// move a handle or materialize a temporary that lives to the end of the expression.
std::optional<bool> PathState::observer_comparison(Cursor expr) {
    auto op=clang_getCursorBinaryOperatorKind(expr);
    if (op!=CXBinaryOperator_EQ && op!=CXBinaryOperator_NE) return {};
    auto parts=children(expr);
    if (parts.size()!=2) return {};
    auto a=expression_call(parts[0]), b=expression_call(parts[1]);
    // Only fold comparisons against literals. Other operands may require
    // protocol-specific observation or have unspecified evaluation order.
    if (a.kind==CXCursor_CXXNullPtrLiteralExpr || a.kind==CXCursor_CXXBoolLiteralExpr)
        std::swap(a,b);
    if (b.kind==CXCursor_CXXNullPtrLiteralExpr && std_call(a,"get"))
        return raw_pointer(a,locals).has_value()==(op==CXBinaryOperator_NE);
    if (b.kind==CXCursor_CXXBoolLiteralExpr && (std_call(a,"expired") || std_call(a,"operator bool")))
        return (predicate(a).flipped==predicate(b).flipped)==(op==CXBinaryOperator_EQ);
    return {};
}

bool PathState::observation(Cursor c) {
    if (passive(c)) return true;
    if (bt_method(c,"Blackboard","get") && pointer_kind(c)!="shared_ptr") {
        auto key=board_key(c);
        auto owner=key_owner(c,key);
        bool output=clang_Cursor_getNumArguments(c)==2;
        if (output && pointer_kind(clang_Cursor_getArgument(c,1))=="shared_ptr") board_get(c,true);
        else if (!output && !key_types[owner].count(key) && escaped.empty())
            throw NoNormalReturn{};
        // An opaque tick can generate scalar entries. Such observations
        // carry no owner and remain covered by the opaque-call diagnostic.
        return true;
    }
    if (bt_method(c,"Blackboard","rootBlackboard")) { board_receiver(c); return true; }
    if (std_call(c,"get") && clang_Cursor_getNumArguments(c)==0) {
        raw_pointer(c,locals);
        return true;
    }
    if (std_call(c,"expired") && clang_Cursor_getNumArguments(c)==0) {
        predicate(c);
        return true;
    }
    if (c.kind==CXCursor_UnexposedExpr || c.kind==CXCursor_ParenExpr ||
        (c.kind==CXCursor_UnaryOperator && clang_getCursorUnaryOperatorKind(c)==CXUnaryOperator_LNot) ||
        (c.kind==CXCursor_BinaryOperator && (clang_getCursorBinaryOperatorKind(c)==CXBinaryOperator_EQ ||
                                             clang_getCursorBinaryOperatorKind(c)==CXBinaryOperator_NE))) {
        auto parts=children(c);
        return !parts.empty() && std::all_of(parts.begin(),parts.end(),[&](Cursor p){return observation(p);});
    }
    return false;
}

Value PathState::construct_owner(Cursor call,const Slots& bindings,const Context& ctx) {
    if (spd_state.spdlog_protocol) {
        auto modeled=spdlog_allocation(call,bindings,ctx);
        if (modeled) return *modeled;
    }
    auto product=allocated_type(call);
    if (qualified_decl(record_for(product))=="std::atomic" && clang_Cursor_getNumArguments(call)==1 &&
        integer_type(clang_Type_getTemplateArgumentAsType(product,0)) && integer_type(clang_Cursor_getArgument(call,0)) &&
        passive(clang_Cursor_getArgument(call,0))) return allocate({position(call),ctx});
    auto plan=constructor_plan(call);
    int count=clang_Cursor_getNumArguments(plan.ctor), argc=clang_Cursor_getNumArguments(call);
    std::vector<Value> values(count);
    std::vector<std::string> kinds(count);
    for (int i=0;i<count;++i) {
        auto param=clang_Cursor_getArgument(plan.ctor,i);
        auto type=clang_getCanonicalType(clang_getCursorType(param));
        auto arg=i<argc ? clang_Cursor_getArgument(call,i) : default_argument(param);
        kinds[i]=pointer_kind(value_type(type));
        if (kinds[i]=="shared_ptr" || kinds[i]=="weak_ptr") {
            auto actual=expression_call(arg);
            bool moved=std_call(actual,"move");
            if (moved) actual=expression_call(clang_Cursor_getArgument(actual,0));
            // Ownership-affecting argument evaluations must have an unambiguous order.
            if ((moved && argc!=1) || (actual.kind!=CXCursor_DeclRefExpr && actual.kind!=CXCursor_CXXNullPtrLiteralExpr) ||
                type.kind==CXType_RValueReference) throw std::runtime_error("unsupported constructor ownership argument");
            if (actual.kind!=CXCursor_CXXNullPtrLiteralExpr) {
                auto from=pointer_kind(actual);
                if ((from!="shared_ptr" && from!="weak_ptr") || (from=="weak_ptr" && kinds[i]=="shared_ptr") ||
                    !clang_equalTypes(clang_Type_getTemplateArgumentAsType(value_type(type),0),
                                      clang_Type_getTemplateArgumentAsType(clang_getCanonicalType(clang_getCursorType(actual)),0)))
                    throw std::runtime_error("unsupported constructor pointer conversion");
            }
            values[i]=eval(actual,bindings,ctx);
            if (moved && type.kind!=CXType_LValueReference && kinds[i]==pointer_kind(actual) &&
                !clang_isConstQualifiedType(clang_getCanonicalType(clang_getCursorType(actual))))
                write(location(actual,bindings),{},arg);
        } else {
            bool stream=qualified_decl(record_for(allocated_type(call)))=="spdlog::sinks::ostream_sink" &&
                pointer_kind(value_type(type))=="basic_ostream" &&
                (pointer_kind(arg)=="basic_ostringstream" || pointer_kind(arg)=="basic_ostream");
            if (!passive(arg) || (!stream && (!integer_type(value_type(type)) || !integer_type(arg))))
                throw std::runtime_error("unsupported constructor scalar or reference argument");
        }
    }
    auto obj=allocate({position(call),ctx});
    for (const auto& init:plan.initializers) {
        auto kind=pointer_kind(init.field);
        if (kind!="shared_ptr" && kind!="weak_ptr") continue;
        int i=init.parameter;
        if ((kinds[i]!="shared_ptr" && kinds[i]!="weak_ptr") || (kinds[i]=="weak_ptr" && kind=="shared_ptr"))
            throw std::runtime_error("unsupported constructor member conversion");
        auto formal=clang_Cursor_getArgument(plan.ctor,i);
        auto formal_type=value_type(clang_getCursorType(formal));
        auto member_type=clang_getCanonicalType(clang_getCursorType(init.field));
        if (member_type.kind==CXType_LValueReference ||
            !preserves_address(clang_Type_getTemplateArgumentAsType(formal_type,0),
                               clang_Type_getTemplateArgumentAsType(member_type,0)))
            throw std::runtime_error("unsupported constructor member pointer conversion");
        write({0,obj,init.field},values[i],init.field);
        if (init.move && kind==kinds[i]) {
            auto param=clang_Cursor_getArgument(plan.ctor,i);
            auto type=clang_getCanonicalType(clang_getCursorType(param));
            if (clang_isConstQualifiedType(formal_type)) continue;
            if (type.kind!=CXType_LValueReference) values[i]={};
            else
                throw std::runtime_error("unsupported move from reference parameter");
        }
    }
    for (const auto& init:plan.initializers) {
        auto formal=clang_Cursor_getArgument(plan.ctor,init.parameter);
        bool supplied=init.parameter<argc;
        auto arg=supplied ? clang_Cursor_getArgument(call,init.parameter) : default_argument(formal);
        auto f=init.field;
        auto kind=pointer_kind(f);
        std::string effect=kind=="shared_ptr"?"strong":kind=="weak_ptr"?"weak":
            clang_getCanonicalType(clang_getCursorType(f)).kind==CXType_LValueReference?"borrowed_reference":"scalar";
        factories->constructor_evidence.insert(constructor_binding_record(call,f,formal,arg,supplied,effect));
    }
    return obj;
}

static bool handle_prvalue(Cursor expr) {
    auto c=expression_call(expr);
    if (c.kind==CXCursor_CXXFunctionalCastExpr)
        return pointer_kind(c)=="shared_ptr" || pointer_kind(c)=="weak_ptr";
    if (c.kind!=CXCursor_CallExpr) return false;
    auto fn=clang_getCursorReferenced(c);
    if (fn.kind==CXCursor_Constructor) return true;
    auto type=clang_getCanonicalType(clang_getCursorResultType(fn));
    return type.kind==CXType_Record && (pointer_kind(type)=="shared_ptr" || pointer_kind(type)=="weak_ptr");
}

// A weak conversion or a predicate observes a handle without consuming it.
// Pin a materialized strong temporary, never a named owner that a callee
// could reset. std::move itself only changes the expression's value category.
Value PathState::observe_handle(Cursor expr,const Slots& bindings,const Context& ctx) {
    auto value=eval(expr,bindings,ctx);
    auto source=expression_call(expr);
    while (std_call(source,"move") && clang_Cursor_getNumArguments(source)==1)
        source=expression_call(clang_Cursor_getArgument(source,0));
    bool acquired=variant && source.kind==CXCursor_MemberRefExpr &&
        variant->selected.count(field_id(clang_getCursorReferenced(source)));
    if (value.group && (handle_prvalue(source) || acquired)) temporary_owners.insert(*value.group);
    return value;
}

Value PathState::eval(Cursor expr, const Slots& locals, std::vector<unsigned> context) {
    auto parts = children(expr);
    if (expr.kind == CXCursor_CXXNullPtrLiteralExpr) return {};
    if (expr.kind == CXCursor_MemberRefExpr && (pointer_kind(expr)=="shared_ptr" || pointer_kind(expr)=="weak_ptr")) {
        return load_owner(location(expr, locals),expr);
    }
    if (expr.kind == CXCursor_DeclRefExpr) {
        unsigned id = slot_id(clang_getCursorReferenced(expr));
        if (locals.count(id) || static_owners.count(id) || references.count(id) || weak_handles.count(id)) return read(local_slot(id));
    }
    if (expr.kind == CXCursor_CallExpr) {
        if (auto slot=element_slot(expr)) return read({slot,{},clang_getNullCursor()});
        auto callee = clang_getCursorReferenced(expr);
        auto temporary=elided_handle_value(expr);
        if (!clang_Cursor_isNull(temporary)) return eval(temporary,locals,context);
        if (bt_state.bt_impl && bt_method(expr,"Blackboard","parent")) return navigate_parent(expr);
        if (bt_state.bt_impl && bt_method(expr,"Blackboard","getEntry")) return lookup_entry(expr);
        if (bt_method(expr,"Tree","rootBlackboard")) return read(location(receiver(expr),locals));
        if (bt_method(expr,"Blackboard","get") && pointer_kind(expr)=="shared_ptr") return board_get(expr);
        if (name(callee)=="lock" && in_std(callee)) return lock_weak(expr);
        if (std_call(expr,"move")) return eval(clang_Cursor_getArgument(expr,0),locals,context);
        if (callee.kind == CXCursor_Constructor && (pointer_kind(expr)=="shared_ptr" || pointer_kind(expr)=="weak_ptr")) {
            int argc = clang_Cursor_getNumArguments(expr);
            if (argc == 0) return {};
            if (argc == 1) {
                auto arg=clang_Cursor_getArgument(expr,0);
                if (pointer_kind(expr)=="shared_ptr" && pointer_kind(arg)=="weak_ptr")
                    throw std::runtime_error("throwing weak_ptr promotion is unsupported");
                if (pointer_kind(expr)=="weak_ptr" && pointer_kind(arg)=="shared_ptr")
                    return observe_handle(arg,locals,context);
                if (pointer_kind(arg)=="shared_ptr" || pointer_kind(arg)=="weak_ptr") {
                    auto element=[](Cursor c) {return clang_Type_getTemplateArgumentAsType(clang_getCanonicalType(clang_getCursorType(c)),0);};
                    if (!preserves_address(element(arg),element(expr))) unsupported_alias(expr);
                }
                return consume(arg,callee,locals);
            }
            if (argc==2 && pointer_kind(expr)=="shared_ptr") {
                auto owner=clang_Cursor_getArgument(expr,0);
                if (pointer_kind(owner)!="shared_ptr") unsupported_alias(expr);
                auto address=raw_pointer(clang_Cursor_getArgument(expr,1),locals);
                // The C++17 aliasing constructor takes its owner by const reference.
                return {observe_handle(owner,locals,context).group,address};
            }
        }
        if (name(callee) == "make_shared" && in_std(callee)) {
            if (clang_Cursor_getNumArguments(expr)>0) {
                try { return construct_owner(expr,locals,context); }
                catch (const PathLimit&) { throw; }
                catch (const EmptyOwner&) { throw; }
                catch (const std::runtime_error& e) {
                    throw std::runtime_error("make_shared "+qualified_decl(record_for(allocated_type(expr)))+
                        " on line "+std::to_string(position(expr,true))+": "+e.what());
                }
            }
            return allocate(factories->default_allocation(expr,context));
        }
        if (callee.kind==CXCursor_CXXMethod && clang_CXXMethod_isStatic(callee) &&
            pointer_kind(expr)=="shared_ptr") {
            auto fn=clang_getCursorDefinition(callee);
            const auto& summary=factories->static_summary(fn);
            std::vector<Value> args;
            for (int i=0;i<clang_Cursor_getNumArguments(expr);++i) {
                auto arg=clang_Cursor_getArgument(expr,i);
                if (arg.kind==CXCursor_UnexposedExpr && children(arg).empty()) {
                    auto param=children(clang_Cursor_getArgument(fn,i));
                    if (param.empty() || !clang_isExpression(param.back().kind))
                        throw std::runtime_error("missing static factory default argument");
                    arg=param.back();
                }
                args.push_back(eval(arg,locals,context));
            }
            auto site=clang_getCursorLocation(summary.allocation);
            CXFile file;
            clang_getExpansionLocation(site,&file,nullptr,nullptr,nullptr);
            OwnerGroup obj{position(summary.allocation),calls->push(context,expr),
                       clang_Location_isFromMainFile(site) ? "" : str(clang_getFileName(file))};
            if (clang_Location_isFromMainFile(clang_getCursorLocation(expr))) obj.factory_call=position(expr);
            obj=allocate(obj);
            for (const auto& binding : summary.fields) {
                write({0,obj,binding.field},args.at(binding.formal),binding.initializer);
                if (bt_method(expr,"Blackboard","create") && name(binding.field)=="parent_bb_")
                    parents[obj]=args.at(binding.formal);
            }
            return obj;
        }
        if (callee.kind == CXCursor_FunctionDecl && clang_Cursor_getNumArguments(expr) == 0) {
            auto obj = factories->resolve(expr, context, *calls);
            if (obj) return allocate(*obj);
            return {};
        }
    }
    if (expr.kind==CXCursor_CXXFunctionalCastExpr && !parts.empty())
        return eval(parts.back(),locals,context);
    if ((expr.kind == CXCursor_UnexposedExpr || expr.kind == CXCursor_ParenExpr) &&
        parts.size() == 1) return eval(parts[0], locals, context);
    throw std::runtime_error("unsupported pointer expression on line " + std::to_string(position(expr,true)));
}

StoredAddress PathState::subobject(Cursor expr,const Slots& bindings) {
    expr=address_operand(expr);
    auto parts=children(expr);
    if (expr.kind==CXCursor_DeclRefExpr && raw_addresses.count(slot_id(clang_getCursorReferenced(expr))))
        return live_address({{},raw_pointer(expr,bindings)},expr);
    if (std_call(expr,"operator->") || std_call(expr,"operator*")) {
        if (clang_Cursor_getNumArguments(expr)!=1) unsupported_alias(expr);
        // A materialized base of p->field survives a call taking that field,
        // even if the parameter is reset before the callee returns.
        return live_address(observe_handle(clang_Cursor_getArgument(expr,0),bindings,context),expr);
    }
    if (expr.kind==CXCursor_MemberRefExpr && parts.size()==1) {
        auto field=clang_getCursorReferenced(expr);
        auto parent=clang_getCursorSemanticParent(field);
        if (field.kind!=CXCursor_FieldDecl || parent.kind==CXCursor_UnionDecl ||
            clang_Cursor_isBitField(field)) unsupported_alias(expr);
        auto offset=clang_Cursor_getOffsetOfField(field);
        if (offset<0 || offset%8!=0) unsupported_alias(expr);
        auto address=subobject(parts.front(),bindings);
        address.offset+=offset/8;
        address.path.push_back(field_id(field));
        return address;
    }
    unsupported_alias(expr);
}

std::optional<StoredAddress> PathState::raw_pointer(Cursor expr,const Slots& bindings) {
    expr=address_operand(expr);
    if (bt_state.bt_impl && bt_method(expr,"Blackboard","rootBlackboard")) return navigate_root(expr);
    if (expr.kind==CXCursor_DeclRefExpr) {
        auto it=raw_addresses.find(slot_id(clang_getCursorReferenced(expr)));
        if (it!=raw_addresses.end()) return it->second;
    }
    if (expr.kind==CXCursor_CXXNullPtrLiteralExpr) return {};
    if (std_call(expr,"get") && pointer_kind(expression_call(method_base(expr)))=="shared_ptr")
        return observe_handle(method_base(expr),bindings,context).stored;
    if (clang_getCursorUnaryOperatorKind(expr)==CXUnaryOperator_AddrOf)
        return subobject(children(expr).at(0),bindings);
    unsupported_alias(expr);
}

Location PathState::location(Cursor expr, const Slots& bindings) {
    expr=expression_call(expr);
    if (expr.kind==CXCursor_CallExpr) {
        if (auto cell=element_slot(expr)) return {cell,{},clang_getNullCursor()};
        if (std_call(expr,"move") && clang_Cursor_getNumArguments(expr)==1)
            return location(clang_Cursor_getArgument(expr,0),bindings);
    }
    auto decl=clang_getCursorReferenced(expr);
    if (expr.kind==CXCursor_DeclRefExpr) {
        auto id=slot_id(decl);
        if (bindings.count(id) || static_owners.count(id) || references.count(id) || weak_handles.count(id)) return local_slot(id);
    }
    auto parts=children(expr);
    if (expr.kind==CXCursor_MemberRefExpr && parts.size()==1) {
        if (decl.kind!=CXCursor_FieldDecl) return location(parts.front(),bindings);
        auto base=subobject(parts.front(),bindings);
        return {0,base.allocation,decl,base.path};
    }
    throw std::runtime_error("unsupported smart pointer slot on line "+std::to_string(position(expr,true)));
}

void PathState::escape_tree_operands(Cursor expr, unsigned site) {
    if (expr.kind==CXCursor_DeclRefExpr) {
        unsigned id=slot_id(clang_getCursorReferenced(expr));
        if (trees.count(id) && locals.at(id).group) escaped[site].insert(*locals.at(id).group);
    }
    for (auto part : children(expr)) escape_tree_operands(part,site);
}

bool PathState::opaque_nonowner_expression(Cursor expr) {
    auto call=expr;
    while (call.kind==CXCursor_UnexposedExpr || call.kind==CXCursor_ParenExpr) {
        auto parts=children(call);
        if (parts.size()!=1) return false;
        call=parts.front();
    }
    if (call.kind!=CXCursor_CallExpr || mentions_owner(expr)) return false;
    escaped.try_emplace(position(call));
    escape_tree_operands(call,position(call));
    return true;
}

std::optional<Location> PathState::reference_location(Cursor arg) {
    auto actual=expression_call(arg);
    // Only a genuine prvalue can initialize a separate lifetime-extended
    // temporary. In particular, std::move is a cast, not a move construction.
    if (handle_prvalue(actual)) return {};
    return location(actual,locals);
}

void PathState::bind_owner(unsigned id, CXType type, Cursor arg) {
    bool ref = type.kind == CXType_LValueReference || type.kind==CXType_RValueReference;
    auto value_type = ref ? clang_getPointeeType(type) : type;
    bool weak=pointer_kind(value_type)=="weak_ptr";
    if (!weak && pointer_kind(value_type)!="shared_ptr")
        throw std::runtime_error("expected a smart pointer binding");
    auto slot=ref ? reference_location(arg) : std::nullopt;
    if (slot) {
        if (!weakened(*slot)) references.emplace(id,*slot);
        else if (clang_isConstQualifiedType(value_type)) locals.emplace(id,load_owner(*slot,arg));
        else throw std::runtime_error("mutable reference to rewritten field");
    }
    else if (type.kind!=CXType_LValueReference || clang_isConstQualifiedType(value_type))
        (weak ? weak_handles : locals).emplace(id, eval(arg,locals,context));
    else throw std::runtime_error("unsupported mutable reference argument");
}

void PathState::necessary_access(unsigned line,const Diagnostics& diagnostics) const {
    if (!variant) return;
    for (const auto& rule:variant->rules) if (rule.kind=="live_before" && rule.line==line) {
        bool found=false;
        for (auto& group:allocated) {
            unsigned alloc_line;
            clang_getExpansionLocation(diagnostics.allocation_location(group),nullptr,&alloc_line,nullptr,nullptr);
            if (!group.allocation_file.empty() || alloc_line!=rule.allocation) continue;
            found=true;
            if (!graph.count(group)) variant->fail(rule.kind,rule.id,line,input_model(),
                "instance "+std::to_string(group.instance)+" released before required access");
        }
        if (!found) variant->fail(rule.kind,rule.id,line,input_model(),"required instance not allocated");
        variant->reached.insert(rule.id);
    }
}

void PathState::verify_exit(unsigned line) {
    using namespace json_output;
    ++variant->exits;
    variant->paths.insert(obj({{"witness",input_model()},{"events",numbers(events)},{"lifetime",lifetime_snapshot(line)}}));
    for (auto& rule:variant->rules) {
        if (rule.kind=="event_any") {
            bool seen=std::any_of(rule.values.begin(),rule.values.end(),[&](int v){return events.count(v);});
            if (!seen) variant->fail(rule.kind,rule.id,line,input_model(),"required event missing on normal exit");
        } else if (rule.kind=="return_in" || (rule.kind=="return_after" && events.count(rule.line))) {
            variant->reached.insert(rule.id);
            auto t=clang_getCanonicalType(clang_getCursorResultType(entry_function));
            if (!smt || !scalar_return || t.kind!=CXType_Int || clang_Type_getSizeOf(t)!=4)
                throw std::runtime_error("return_in requires an SMT-mode int32 return");
            auto& value=*scalar_return;
            auto bad=value.ctx().bool_val(true);
            for (auto v:rule.values) bad=bad && value!=value.ctx().bv_val(v,32);
            auto path=smt_path;
            if (smt->check(path,bad,line,entry_deadline))
                variant->fail(rule.kind,rule.id,line,obj({path.witness.begin(),path.witness.end()}),"return outside allowed set");
        }
    }
}

Predicate PathState::predicate(Cursor expr) {
    auto parts = children(expr);
    if ((expr.kind == CXCursor_ParenExpr || expr.kind == CXCursor_UnexposedExpr) && parts.size() == 1)
        return predicate(parts.front());
    if (bt_state.bt_impl && name(expr)=="operator bool" && expr.kind==CXCursor_CallExpr) {
        auto base=expression_call(method_base(expr));
        auto it=bt_state.locked_views.find(slot_id(clang_getCursorReferenced(base)));
        if (it!=bt_state.locked_views.end()) return {{},{},it->second.has_value()};
    }
    if (std_call(expr,"operator bool") && pointer_kind(expression_call(method_base(expr)))=="shared_ptr")
        return {{},{},observe_handle(method_base(expr),locals,context).stored.has_value()};
    if (std_call(expr,"expired") && pointer_kind(expression_call(method_base(expr)))=="weak_ptr")
        return {{},{},!lock_weak(expr).group};
    if (expr.kind==CXCursor_DeclRefExpr) {
        auto it=bool_snapshots.find(slot_id(clang_getCursorReferenced(expr)));
        if (it!=bool_snapshots.end()) return {{},{},it->second};
    }
    if (expr.kind == CXCursor_UnaryOperator &&
        clang_getCursorUnaryOperatorKind(expr) == CXUnaryOperator_LNot) {
        auto result = predicate(parts.at(0));
        result.flipped = !result.flipped;
        return result;
    }
    if (expr.kind == CXCursor_CXXBoolLiteralExpr) {
        auto result = clang_Cursor_Evaluate(expr);
        if (!result) throw std::runtime_error("cannot evaluate bool literal");
        bool value = clang_EvalResult_getAsInt(result) != 0;
        clang_EvalResult_dispose(result);
        return {{}, {}, value};
    }
    auto param = clang_getCursorReferenced(expr);
    if (expr.kind != CXCursor_DeclRefExpr || param.kind != CXCursor_ParmDecl ||
        clang_getCanonicalType(clang_getCursorType(param)).kind != CXType_Bool)
        throw std::runtime_error("expected a bool parameter or literal on line " +
                                 std::to_string(position(expr,true)));
    auto bound = bool_arguments.find(slot_id(param));
    if (bound != bool_arguments.end()) return bound->second;
    return {slot_id(param), name(param), false};
}

void PathState::note_access(const Location& slot,bool writing) {
    auto& args=*evaluating_args;
    auto key=slot.owner ? std::make_pair(slot.owner->instance,slot_key(slot))
                        : std::make_pair(size_t(slot.local),std::string{});
    auto [it,first]=args.accesses.try_emplace(key,args.index,writing);
    auto& [index,written]=it->second;
    // C++17 permits either initialization order. A reference binding alone
    // does not read the value; actual reads are delayed until call entry.
    if (!first && index!=args.index && (written || writing))
        throw std::runtime_error("order-dependent smart pointer arguments on line "+std::to_string(args.line));
    written|=writing;
}

PathState PathState::enter(Cursor call, Cursor fn, Writebacks& writebacks) {
    std::map<unsigned,Closure> callback_args;
    std::map<unsigned,std::deque<Closure>> sequence_args;
    ScalarEnv scalar_args;
    std::map<unsigned,unsigned> scalar_borrowed, aliases;
    Slots weak_arguments;
    std::map<unsigned,unsigned> weak_borrows;
    Slots arguments;
    std::map<unsigned, Location> refs;
    std::map<unsigned, Predicate> predicates;
    std::map<unsigned, unsigned> borrowed;
    int count = clang_Cursor_getNumArguments(fn);
    if (count != clang_Cursor_getNumArguments(call) || clang_Cursor_isVariadic(fn))
        throw std::runtime_error("expected fixed arity direct call");
    if (count>1) evaluating_args=ArgumentAccess{position(call,true),0,{}};
    for (int i = 0; i < count; ++i) {
        if (evaluating_args) evaluating_args->index=i;
        Cursor arg = clang_Cursor_getArgument(call, i);
        Cursor param = clang_Cursor_getArgument(fn, i);
        unsigned id = slot_id(param);
        auto type = clang_getCanonicalType(clang_getCursorType(param));
        if (smt && integer_type(type)) {
            scalar_args.emplace(id,smt->define(smt_path,id,scalar_value(arg)));
            continue;
        }
        if (type.kind == CXType_Bool) {
            predicates.emplace(id, predicate(arg));
            continue;
        }
        bool ref = type.kind == CXType_LValueReference;
        auto target = ref ? clang_getPointeeType(type) : type;
        if (pointer_kind(target)=="function" || callback_protocol::function_sequence(target)) {
            if (ref && !clang_isConstQualifiedType(target))
                throw std::runtime_error("mutable callback argument");
            if (pointer_kind(target)=="function") callback_args[id]=make_closure(arg);
            else {
                auto source=expression_call(arg);
                if (source.kind==CXCursor_CallExpr && clang_CXXConstructor_isCopyConstructor(clang_getCursorReferenced(source)))
                    source=clang_Cursor_getArgument(source,0);
                auto seq=callback_sequences.find(sequence_source(source));
                if (seq==callback_sequences.end()) throw std::runtime_error("unsupported callback sequence argument");
                sequence_args[id]=seq->second;
            }
            continue;
        }
        if (mentions_callback(arg)) throw std::runtime_error("callback passed to unsupported helper");
        if (smt && ref && integer_type(target)) {
            auto actual=expression_call(arg);
            auto cell=scalar_cell(slot_id(clang_getCursorReferenced(actual)));
            // A conversion may materialize a temporary even for a named operand.
            if (actual.kind==CXCursor_DeclRefExpr && scalar_cells.count(cell) &&
                clang_getCanonicalType(clang_getCursorType(actual)).kind==clang_getCanonicalType(target).kind) {
                auto [it,first]=scalar_borrowed.emplace(cell,id);
                if (first) {
                    scalar_args.emplace(id,smt->define(smt_path,id,scalar_value(actual)));
                    writebacks.scalars.emplace(id,cell);
                } else {
                    aliases.emplace(id,it->second);
                    scalar_args.emplace(id,scalar_args.at(it->second));
                }
            } else if (clang_isConstQualifiedType(target)) {
                scalar_args.emplace(id,smt->define(smt_path,id,scalar_value(arg)));
            } else throw std::runtime_error("unsupported mutable scalar reference");
            continue;
        }
        if (pointer_kind(target)=="weak_ptr") {
            if (ref && !clang_isConstQualifiedType(target)) throw std::runtime_error("mutable weak parameter unsupported");
            auto slot=ref ? reference_location(arg) : std::nullopt;
            if (slot) {
                if (slot->owner) refs.emplace(id,*slot);
                else weak_borrows.emplace(id,slot->local);
            } else weak_arguments.emplace(id,eval(arg,locals,context));
            continue;
        }
        if (pointer_kind(target) != "shared_ptr") {
            if (!passive(arg) || mentions_owner(arg))
                throw std::runtime_error("unsupported non-owner argument on line "+std::to_string(position(arg,true)));
            continue;
        }
        auto binding=ref ? reference_location(arg) : std::nullopt;
        if (binding) {
            Location slot = *binding;
            if (weakened(slot)) {
                if (!clang_isConstQualifiedType(target)) throw std::runtime_error("mutable parameter bound to rewritten field");
                auto locked=load_owner(slot,arg);
                if (locked.group) temporary_owners.insert(*locked.group);
                arguments.emplace(id,locked);
            } else if (slot.owner || static_owners.count(slot.local)) refs.emplace(id, slot);
            else {
                auto [cell, first] = borrowed.emplace(slot.local, id);
                if (!first) refs.emplace(id, Location{cell->second, {}, clang_getNullCursor()});
                if (!clang_isConstQualifiedType(target))
                    writebacks.owners.emplace(cell->second, slot.local);
            }
        } else {
            if (ref && !clang_isConstQualifiedType(target))
                throw std::runtime_error("unsupported mutable reference argument");
            // A temporary bound to a const reference survives the call until
            // the caller's full-expression ends. A by-value parameter instead
            // owns its prvalue directly and may reset it in the callee.
            arguments.emplace(id, ref ? observe_handle(arg,locals,context) : eval(arg,locals,context));
        }
    }
    // A sibling argument may move from a referenced cell. All references
    // see its value at call entry, regardless of argument evaluation order.
    evaluating_args.reset();
    for (const auto& [formal,actual]:weak_borrows)
        weak_arguments.emplace(formal,read({actual,{},clang_getNullCursor()}));
    for (const auto& [actual,formal]:borrowed)
        arguments.emplace(formal,read({actual,{},clang_getNullCursor()}));
    PathState result = *this;
    container_roots(result.outer_roots,&borrowed);
    result.containers.clear();
    result.elements.clear();
    callback_roots(result.outer_roots);
    result.callbacks=std::move(callback_args);
    result.callback_slots.clear();
    result.isolate_callback_storage();
    result.range_sources.clear();
    result.outer_roots.insert(temporary_owners.begin(),temporary_owners.end());
    result.scalar_aliases=std::move(aliases);
    result.scalars = std::move(scalar_args);
    result.scalar_cells.clear();
    for (const auto& item : result.scalars) result.scalar_cells.insert(item.first);
    result.scalar_return.reset();
    result.returned={};
    result.return_site=0;
    result.finish_expression();
    result.iterations.clear();
    result.raw_addresses.clear();
    result.bool_snapshots.clear();
    result.weak_handles=std::move(weak_arguments);
    result.trees.clear();
    result.locals = std::move(arguments);
    result.references = std::move(refs);
    result.bool_arguments = std::move(predicates);
    result.callback_sequences=std::move(sequence_args);
    auto forward=[&](const Closure& target) {
        for (auto [cell,stamp]:target.borrowed) {
            auto prior=forwarded_cells.find(cell);
            if ((target.origin!=context && (prior==forwarded_cells.end() || prior->second!=target.origin)) ||
                !generations.count(cell) || generations.at(cell)!=stamp)
                throw std::runtime_error("dangling callback argument");
            if (borrowed.count(cell) || scalar_borrowed.count(cell) || ((result.scalar_cells.count(cell) || result.locals.count(cell)) && !result.forwarded_cells.count(cell)))
                throw std::runtime_error("callback argument aliases another parameter");
            if (locals.count(cell)) {
                result.locals.emplace(cell,locals.at(cell));
                writebacks.owners[cell]=cell;
            } else if (scalars.count(cell)) {
                result.scalars.emplace(cell,scalars.at(cell));
                result.scalar_cells.insert(cell);
                writebacks.scalars[cell]=cell;
            } else throw std::runtime_error("unsupported callback argument borrow");
            result.forwarded_cells.emplace(cell,target.origin);
        }
    };
    for (const auto& [id,f]:result.callbacks) forward(f);
    for (const auto& [id,seq]:result.callback_sequences) for (const auto& f:seq) forward(f);
    for (const auto& [id, obj] : locals)
        if (obj.group && !borrowed.count(id) && !result.forwarded_cells.count(id))
            result.outer_roots.insert(*obj.group);
    result.context = calls->push(context, call);
    // Diagnostic breadcrumbs are excluded from lattice identity.
    result.call_lines.push_back(position(call,true));
    return result;
}
