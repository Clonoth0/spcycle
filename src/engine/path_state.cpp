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
    static_owners.try_emplace(position(var));
}

void PathState::statement(Cursor stmt) {
    if(signals) {
        auto c=expression_call(stmt);
        if(c.kind==CXCursor_CStyleCastExpr && clang_getCursorType(c).kind==CXType_Void &&
           children(c).size()==1 && expression_call(children(c).front()).kind==CXCursor_IntegerLiteral) return;
    }
    if (bt_impl) protocol_line=position(stmt,true);
    if (spdlog_protocol) { protocol_line=position(stmt,true); if (spdlog_statement(stmt)) return; }
    if (stmt.kind == CXCursor_UnexposedExpr) {
        auto parts = children(stmt);
        if (parts.size() == 1) {
            statement(parts.front());
            return;
        }
    }
    if (!signals && callback_statement(stmt)) return;
    if (!containers.empty() && container_statement(stmt)) return;
    if(store_scalar_borrow(stmt)) return;
    if(signals && signal_statement(stmt)) return;
    if (smt && update_scalar(stmt)) return;
    if (smt && clang_isExpression(stmt.kind) && integer_type(stmt)) {
        auto term=smt->translate(stmt,scalars,call_results);
        if (term) { checked(*term); return; }
    }
    if (stmt.kind==CXCursor_VarDecl && persistent_local(stmt)) {
        declare_static_owner(stmt);
        return;
    }
    if (stmt.kind==CXCursor_VarDecl && !(smt && integer_type(stmt))) {
        bind_owner(position(stmt),clang_getCanonicalType(clang_getCursorType(stmt)),clang_Cursor_getVarDeclInitializer(stmt));
        return;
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
            if (!signals && callback_declaration(var)) continue;
            if (bt_impl && bt_method(expression_call(init),"Blackboard","getAnyLocked")) {
                lock_entry(var,expression_call(init)); continue;
            }
            auto type=clang_getCanonicalType(clang_getCursorType(var));
            if (container_kind(type)!=ContainerKind::Other) {
                auto ctor=expression_call(init);
                if (ctor.kind!=CXCursor_CallExpr || clang_getCursorReferenced(ctor).kind!=CXCursor_Constructor ||
                    clang_Cursor_getNumArguments(ctor)!=0)
                    throw std::runtime_error("unsupported container initializer on line "+std::to_string(position(var,true)));
                containers.try_emplace(position(var));
                continue;
            }
            if (smt && type.kind==CXType_LValueReference && integer_type(clang_getPointeeType(type))) {
                auto actual=expression_call(init);
                auto cell=scalar_cell(position(clang_getCursorReferenced(actual)));
                if (actual.kind!=CXCursor_DeclRefExpr || !scalars.count(cell) ||
                    clang_getCanonicalType(clang_getCursorType(actual)).kind!=clang_getCanonicalType(clang_getPointeeType(type)).kind)
                    throw std::runtime_error("unsupported scalar reference initializer");
                auto id=position(var);
                scalar_cells.insert(id);
                scalar_aliases.emplace(id,cell);
                scalars.insert_or_assign(id,scalars.at(cell));
                continue;
            }
            if (type.kind==CXType_Pointer && !clang_Cursor_isNull(init)) {
                auto raw=expression_call(init);
                if (raw.kind==CXCursor_CXXNullPtrLiteralExpr || clang_getCursorUnaryOperatorKind(raw)==CXUnaryOperator_AddrOf ||
                    (std_call(raw,"get") && pointer_kind(expression_call(method_base(raw)))=="shared_ptr") ||
                    (raw.kind==CXCursor_DeclRefExpr && raw_addresses.count(position(clang_getCursorReferenced(raw))))) {
                    raw_addresses[position(var)]=raw_pointer(init,locals);
                    continue;
                }
            }
            if (type.kind==CXType_Bool && !clang_Cursor_isNull(init)) {
                auto test=expression_call(init);
                while (clang_getCursorUnaryOperatorKind(test)==CXUnaryOperator_LNot)
                    test=expression_call(children(test).at(0));
                if (std_call(test,"expired") || std_call(test,"operator bool")) {
                    if(signals && std_call(test,"expired")) signal_expiry(test);
                    bool value=predicate(init).flipped;
                    bool_snapshots[position(var)]=value;
                    if (spdlog_protocol && std_call(test,"expired")) {
                        auto label=name(var);
                        if (label=="expired") visit_expiry(test,"pool_expired_at_release");
                        if (label=="retained") visit_expiry(test,"queued_logger_alive",true);
                        if (label=="released_after_drain") visit_expiry(test,label);
                    }
                    if (smt) scalar_store(position(var),smt->boolean(value));
                    continue;
                }
            }
            if (spdlog_protocol) {
                auto category=pointer_kind(type);
                if (category=="basic_ostringstream" || category=="basic_istringstream" || category=="basic_string" || category=="promise" || category=="future") continue;
                if (integer_type(type) && name(expression_call(init))=="load") {
                    if (name(var)=="stopped_at_release")
                        protocol_metrics["worker_stopped_at_release"]=protocol_metrics["stop_callbacks"];
                    // This scalar is only printed by the reviewed reporting footer.
                    invalidate_scalar(position(var));
                    continue;
                }
            }
            if (smt && integer_type(type)) {
                auto id = position(var);
                scalar_cells.insert(id);
                scalars.erase(id);
                if (!clang_Cursor_isNull(init)) {
                    if (contains_call(init) && !smt->translate(init,scalars,call_results) &&
                        (observation(init) || opaque_nonowner_expression(init))) continue;
                    scalar_store(id,assigned_value(init));
                }
                continue;
            }
            auto target=type.kind==CXType_LValueReference ? clang_getPointeeType(type) : type;
            auto call=expression_call(init);
            auto record=clang_getTypeDeclaration(target);
            if (name(record)=="Tree" && name(clang_getCursorSemanticParent(record))=="BT") {
                if (type.kind==CXType_LValueReference)
                    throw std::runtime_error("Tree reference alias is unsupported");
                locals[position(var)]=tree_value(call);
                trees.insert(position(var));
                continue;
            }
            if (pointer_kind(target)=="weak_ptr") {
                if (type.kind==CXType_LValueReference) throw std::runtime_error("local weak reference unsupported");
                weak_handles[position(var)]=eval(init,locals,context);
                continue;
            }
            if (pointer_kind(target)!="shared_ptr" && observation(init)) continue;
            if (pointer_kind(target)=="shared_ptr") bind_owner(position(var),type,init);
            else if (!(passive(init) || (clang_Cursor_isNull(init) && target.kind>=CXType_Bool &&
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
        auto id=position(lhs);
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
    for (const auto& item:containers) item.second.retain(held);
    for (const auto& obj:held) ++incoming[obj];
    for (const auto& obj : outer_roots) ++incoming[obj];
    for (const auto& [key,slot]:cache_slots) {
        const auto& effect=cache_effects.at(key.site);
        if (effect.strong && effect.storage!=CacheStorage::Member && slot.value.group) ++incoming[*slot.value.group];
    }
    for (const auto& obj : lock_temporaries) ++incoming[obj];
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
        if (pools.count(obj)) {
            if (stage==Stage::Begin) {
                if (gated_pools.count(obj)) throw std::runtime_error("pool destruction would join a blocked worker");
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
                    ++protocol_metrics["stop_callbacks"];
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
        signal_moment("dispose",obj.instance,signal_site);
        if(signals && signals->snapshots)
            signal_disposals.push_back(json_output::obj({{"instance",std::to_string(obj.instance)},{"line",std::to_string(signal_site)}}));
        graph.erase(obj);
        field_values.erase(obj);
        board_entries.erase(obj);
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
            auto ptr=[&](Cursor c){return pointer_kind(c)=="shared_ptr" ? next.eval(c,next.locals,next.context).stored : next.raw_pointer(c,next.locals);};
            bool equal=ptr(a)==ptr(b);
            if ((name(fn)=="operator==" ? equal : !equal)==truth) return {next};
            return {};
        }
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
                        invalidate_scalar(position(clang_getCursorReferenced(c)));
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
    if(signals) signals2_model::walk(stmt,[&](Cursor c){
        if(c.kind==CXCursor_CallExpr && signals->deadlines.count(position(c))) signal_expiry(c);
    });
    if (variant && cleanup_sample && !bool_snapshots.at(*cleanup_sample))
        variant->fail("released_before_cleanup","returned_expiry",position(stmt,true),input_model(),
                      "expiry observation returned false before Blackboard cleanup");
    if (bt_impl && !value.empty()) {
        auto call=expression_call(value.front());
        if (std_call(call,"expired")) {
            auto watched=eval(method_base(call),locals,context);
            if (!watched.group) throw std::runtime_error("Blackboard release observer did not match a control block");
            bool expired=!graph.count(*watched.group);
            check_observer("released_at_return",expired,call,watched,clang_getNullCursor());
            if (!expired) for (const auto& [key,slot]:cache_slots) {
                const auto& e=cache_effects.at(key.site);
                if (e.strong && slot.value.group && slot.value.group->instance==watched.group->instance) cache_holders.insert(field_id(e.declaration));
            }
            board_observer=std::make_pair(position(call,true),watched.group->instance);
            board_return=int(expired);
            if (smt) scalar_return=smt->boolean(expired).ctx().bv_val(*board_return,32);
            return;
        }
        auto constant=clang_Cursor_Evaluate(value.front());
        if (constant) {
            if (clang_EvalResult_getKind(constant)==CXEval_Int) board_return=clang_EvalResult_getAsInt(constant);
            clang_EvalResult_dispose(constant);
            if (board_return && !smt) return;
        }
    }
    if (smt && !value.empty() && integer_type(value.front())) {
        scalar_return = assigned_value(value.front());
        return;
    }
    if (!value.empty() && (pointer_kind(value.front())=="shared_ptr" || !passive(value.front())))
        returned = eval(value.front(), locals, context);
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
        locals.at(actual) = output.locals.at(formal);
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
    containers.erase(id);
    if (auto record=member_sequences.find(id);record!=member_sequences.end()) {
        for (const auto& item:record->second) {
            containers.erase(item.second);
            callback_sequences.erase(item.second);
        }
        member_sequences.erase(record);
    }
    scalar_aliases.erase(id);
    scalars.erase(id);
    scalar_cells.erase(id);
    trees.erase(id);
    if (auto it=locked_views.find(id);it!=locked_views.end()) {
        if (it->second && !graph.count(it->second->allocation)) throw std::runtime_error("dangling Blackboard lock at unlock");
        locked_views.erase(it);
    }
    for(auto& [field,borrow]:scalar_borrows)
        if(borrow.cell==id && borrow.frame==context) borrow.alive=false;
    local_signals.erase(id);
    connections.erase(id); 
    raw_addresses.erase(id);
    bool_snapshots.erase(id);
    weak_handles.erase(id);
    locals.erase(id);
    references.erase(id);
    bool_arguments.erase(id);
}
