#include "engine/path_state.hpp"
#include "frontend/cfg.hpp"
#include "repair/exit_reset.hpp"
#include "frontend/compilation_db.hpp"

namespace {
bool can_summarize_loop(const PathState& state,Cursor loop,const std::vector<unsigned>& bases,
                        const VariantCheck* variant) {
    if (state.iterations.count(position(loop))) return false;
    for (auto slot:bases) {
        // Aliasing shared_ptrs may own another allocation, so a field write
        // could leave the next iteration with a dangling base.
        auto it=state.locals.find(slot);
        if (it==state.locals.end()) return false;
        const auto& value=it->second;
        if (!value.group || !value.stored || *value.group<value.stored->allocation ||
            value.stored->allocation<*value.group) return false;
    }
    if (variant) {
        // Do not skip a repeated observation or an event on the increment.
        auto first=position(loop,true),last=end_line(loop);
        auto inside=[&](unsigned line){return first<=line && line<=last;};
        for (const auto& rule:variant->rules)
            if (inside(rule.line) || (rule.kind=="event_any" &&
                std::any_of(rule.values.begin(),rule.values.end(),inside))) return false;
    }
    return true;
}
}

void ControlFlow::run(Cursor entry_function, Cursor body, const Limits& limits, unsigned boundary, bool json, Clock::time_point start, VariantCheck* variant) {
    DeclarationSlots slots;
    scalar_calls=limits.smt;
    std::string limitation;
    int entry=-1;
    CacheModel spdlog_model("spdlog_cache_release");
    signals2_model::Model signal_model;
    const CacheModel* caches=limits.board_impl;
    try {
        if (limits.board_impl && !limits.board_impl->limitation.empty()) throw std::runtime_error(limits.board_impl->limitation);
        signal_model.inspect(entry_function);
        if(!signal_model.slots.empty()) {
            if(!limits.smt) throw std::runtime_error("signal callback scalar writes require SMT");
            caches=&signal_model;
        }
        spdlog_entry=!limits.fenced_through && reviewed_spdlog_entry(entry_function,false);
        if (spdlog_entry && (variant || limits.joint_repair || limits.verify)) {
            caches=&spdlog_model;
            spdlog_model.effects=validate_spdlog_schedule(entry_function,0,&spdlog_model);
        }
        if (caches && variant) for (const auto& id:variant->selected)
            if (!caches->rewrites.count(id)) throw std::runtime_error("unreviewed persistent cache rewrite");
        if (limits.fenced_through) validate_spdlog_schedule(entry_function,limits.fenced_through);
        // Preserve per-iteration observations and specialized protocol traces.
        summarize_loops=limits.loop_summary && limits.max_loop_iterations>0 &&
            !boundary && limits.contracts_file.empty() && !limits.independent_guards &&
            !caches && !spdlog_entry && !limits.fenced_through;
        entry=scope(body,-1,-1,true);
        // Return observations may precede the first conditional. Preserve a
        // coherent input for every snapshot and by-value callback predicate.
        for(const auto& [id,input]:signal_model.input_bools) entry=branch(input,entry,entry);
    }
    catch (const std::runtime_error& error) {
        limitation=error.what();
    }
    Diagnostics diagnostics(entry_function);
    RecoveryChecks recovery(read_contracts(limits.contracts_file,name(entry_function)));
    std::optional<JointRepair> repair;
    if (!variant && (limits.joint_repair || limits.verify)) repair.emplace(entry_function,limits.repair_cost,limits.include_rooted_cycles.value_or(false),*limits.profile,caches,limits.static_usage ? &diagnostics : nullptr,summarize_loops);
    FactorySummaries factories;
    std::optional<SmtSolver> smt;
    if (limits.smt) smt.emplace(entry_function,limits.solver_timeout_ms,limits.dump_smt,*limits.profile,limits.independent_guards,limits.learn_conflicts,limits.reuse_models);
    struct Frame {
        int resume;
        bool standalone;
        Cursor call;
        PathState caller;
        PathState::Writebacks writes;
        std::shared_ptr<const Frame> parent;
    };
    using Stack = std::shared_ptr<const Frame>;
    struct Task { int id; PathState state; Stack stack; };
    std::map<std::string,int> procedure_entries;
    std::deque<Task> work;
    size_t merged=0, summarized=0;
    std::set<int> discovered;
    CallBounds calls{limits.max_call_depth};
    const auto deadline = start + std::chrono::seconds(limits.analysis_timeout_s);
    size_t admitted = 0, pushes = 0, pops = 0;
    std::set<std::string> cutoffs;
    auto enqueue = [&](int id, PathState state, Stack stack) {
        if (admitted == limits.max_states) {
            cutoffs.insert("max_states");
            return;
        }
        ++admitted;
        Task task{id, std::move(state), std::move(stack)};
        if (limits.search==SearchOrder::DepthFirst ||
            (limits.search==SearchOrder::Coverage && discovered.insert(id).second))
            work.push_front(std::move(task));
        else work.push_back(std::move(task));
    };
    if (entry >= 0) enqueue(entry, PathState(calls, factories, entry_function, smt ? &*smt : nullptr, deadline,variant,limits.fenced_through!=0 || spdlog_entry,limits.board_impl,caches,signal_model.slots.empty()?nullptr:&signal_model,limits.summaries.get()), {});
    std::map<std::string, std::string> witnesses;
    std::set<size_t> live_counts;
    std::set<std::string> lifetime_snapshots;
    std::set<OwnerGroup> allocated;
    std::set<std::string> protocol_exits, board_observations;
    const auto cleanup=(!boundary && limits.contracts_file.empty() && !limits.fenced_through)
        ? cleanup_expectation(body) : std::nullopt;
    std::set<std::string> cleanup_points,cleanup_coverage,signal_coverage,signal_traces;
    bool observed = false;
    auto observe=[&](const PathState& state,const std::string& event,unsigned line) {
        if(!signal_model.slots.empty() && event=="exit") {
            if(state.signal_deadlines().empty()) throw std::runtime_error("missing signal expiry observation");
            signal_traces.insert(state.signal_trace());
            signal_coverage.insert(state.signal_coverage());
            cleanup_points.insert(state.signal_deadlines().begin(),state.signal_deadlines().end());
            if(repair) repair->require_protocol_fields(state.protocol_obligations);
            if(variant) variant->signal_replays.insert(state.signal_trace());
        }
        if ((spdlog_entry || limits.board_impl) && event=="exit") {
            auto terminating=state; // main-return snapshot precedes teardown of TLS and static owners
            auto trace=terminating.protocol_result(line);
            protocol_exits.insert(trace);
            if (repair) {
                repair->require_caches(state.cache_holders);
                repair->require_protocol_fields(state.protocol_obligations);
            }
            if (spdlog_entry && variant) {
                state.verify_spdlog_exit(line);
                variant->spdlog_replays.insert(trace);
            }
            if (limits.board_impl) {
                board_observations.insert(state.board_observation());
                if (variant) {
                    state.verify_board_observation(line);
                    variant->board_replays.insert(trace);
                }
            }
        }
        bool structural=boundary ? line==boundary : event=="exit";
        if (!structural && !recovery.observes(event,line)) return;
        state.report(event,line,witnesses,diagnostics,recovery,repair ? &*repair : nullptr,structural);
        if (structural) {
            observed=true;
            if (json) lifetime_snapshots.insert(state.lifetime_snapshot(line));
            live_counts.insert(state.live_count());
            allocated.insert(state.allocated.begin(),state.allocated.end());
        }
    };
    size_t steps = 0, queries = 0;
    try {
        while (!work.empty()) {
            if (Clock::now() >= deadline) { cutoffs.insert("analysis_timeout"); break; }
            ++steps;
            auto [id, state, stack] = std::move(work.front());
            work.pop_front();
            // Lowering a newly reached procedure can grow blocks.
            const auto block = blocks[id];
            state.at_release_site(block.event==Event::Leave ? end_line(block.cursor) : position(block.cursor,true));
            if (!loop_summaries.empty() && (block.event==Event::CountedLoop || block.event==Event::WhileEnter)) {
                auto summary=loop_summaries.find(id);
                if (summary!=loop_summaries.end() &&
                    can_summarize_loop(state,block.cursor,summary->second.bases,variant)) {
                    ++summarized;
                    enqueue(summary->second.entry,std::move(state),stack);
                    continue;
                }
            }
            if (block.event==Event::WhileEnter || block.event==Event::WhileExit) {
                auto site=position(block.cursor);
                if (block.event==Event::WhileExit) state.iterations.erase(site);
                else if (state.iterations[site] == limits.max_loop_iterations) {
                    cutoffs.insert("max_loop_iterations");
                    continue;
                } else ++state.iterations[site];
                enqueue(block.next,std::move(state),stack);
                continue;
            }
            if (block.event==Event::SequenceLoop) {
                auto& index=state.iterations[position(block.cursor)];
                if (state.bind_sequence_element(block.cursor,index)) {
                    if (index==limits.max_loop_iterations) { cutoffs.insert("max_loop_iterations"); continue; }
                    ++index;
                    enqueue(block.next,std::move(state),stack);
                } else {
                    state.iterations.erase(position(block.cursor));
                    enqueue(block.alternate,std::move(state),stack);
                }
                continue;
            }
            if (block.event==Event::SummaryIteration) {
                state.induction(block.cursor,block.trips);
                enqueue(block.next,std::move(state),stack);
                continue;
            }
            if (block.event == Event::CountedLoop) {
                auto& i = state.iterations[position(block.cursor)];
                if (i < block.trips) {
                    if (i == limits.max_loop_iterations) { cutoffs.insert("max_loop_iterations"); continue; }
                    if (smt) state.induction(children(children(block.cursor).front()).front(),i);
                    ++i;
                    enqueue(block.next,std::move(state),stack);
                } else {
                    if (smt) state.drop(slot_id(children(children(block.cursor).front()).front()));
                    state.iterations.erase(position(block.cursor));
                    enqueue(block.alternate,std::move(state),stack);
                }
                continue;
            }
            try {
                if (variant && (block.event==Event::Call || block.event==Event::Statement || block.event==Event::Return))
                    state.necessary_access(position(block.cursor,true),diagnostics);
                if (block.event==Event::Statement) {
                    bool more=false;
                    unsigned serial=0;
                    Cursor target=state.pending_callback(block.cursor,more,serial);
                    if (!clang_Cursor_isNull(target)) {
                        const auto key="lambda:"+std::to_string(position(target));
                        auto [it,fresh]=procedure_entries.try_emplace(key,-1);
                        if (fresh) it->second=scope(target,-1,-1,true);
                        PathState::Writebacks writes;
                        auto bound=state.enter_callback(block.cursor,writes);
                        state.advance_dispatch(more,serial);
                        auto frame=std::make_shared<Frame>(Frame{more?id:block.next,!more,block.cursor,std::move(state),std::move(writes),stack});
                        ++pushes;
                        enqueue(it->second,std::move(bound),std::move(frame));
                        continue;
                    }
                    state.advance_dispatch(false,0);
                }
                if (block.event == Event::Call) {
                    auto fn = clang_getCursorDefinition(clang_getCursorReferenced(block.cursor));
                    if (clang_Cursor_isNull(fn) || !clang_Location_isFromMainFile(clang_getCursorLocation(fn))) {
                        state.opaque_call(block.cursor);
                        state.release();
                        if (!stack && block.standalone_call) observe(state,"after",end_line(block.cursor));
                        enqueue(block.next,std::move(state),stack);
                        continue;
                    }
                    if (clang_getCanonicalType(clang_getCursorResultType(fn)).kind != CXType_Void && !(smt && integer_type(block.cursor)))
                        throw std::runtime_error("expected a visible void helper on line " +
                                                 std::to_string(position(block.cursor,true)));
                    PathState::Writebacks writes;
                    auto bound = state.enter(block.cursor, fn, writes);
                    auto [it, fresh] = procedure_entries.try_emplace(field_id(fn), -1);
                    if (fresh) {
                        for (auto child : children(fn))
                            if (child.kind == CXCursor_CompoundStmt)
                                it->second = scope(child, -1, -1, true);
                        if (it->second < 0) throw std::runtime_error("missing helper body");
                    }
                    auto frame = std::make_shared<Frame>(Frame{block.next, block.standalone_call, block.cursor, std::move(state), std::move(writes), stack});
                    ++pushes;
                    enqueue(it->second, std::move(bound), std::move(frame));
                    continue;
                }
                if (block.event == Event::Branch || block.event == Event::While) {
                    // Both successors have the identical frame, heap and scalar environment.
                // For a total side-effect-free guard their disjunction is the original prefix.
                if (limits.state_merge && signal_model.slots.empty() && block.event==Event::Branch && block.next==block.alternate &&
                    block.finish_true && block.finish_false && state.total_scalar_guard(block.cursor)) {
                    ++merged;
                    state.finish_expression();
                    state.release();
                    enqueue(block.next,std::move(state),stack);
                    continue;
                }
                for (bool truth : {true,false}) {
                        const auto query_end = smt ? deadline : std::min(deadline, Clock::now() + std::chrono::milliseconds(limits.solver_timeout_ms));
                        std::vector<PathState> branches;
                        try {
                            branches = state.constrain(block.cursor, truth, queries, query_end);
                            if (Clock::now() >= query_end)
                                throw PathLimit(smt ? "analysis_timeout" : "solver_timeout");
                        } catch (const NoNormalReturn&) {
                            if (variant) cutoffs.insert("variant has unmodeled or undefined termination");
                            continue;
                        } catch (const PathLimit& limit) {
                            if (Clock::now() >= deadline) throw PathLimit("analysis_timeout");
                            cutoffs.insert(limit.what());
                            continue; // The complementary successor still has its own query.
                        }
                        for (auto& branch : branches) {
                            if (truth ? block.finish_true : block.finish_false) {
                                branch.finish_expression();
                                branch.release();
                            }
                            if (block.event == Event::While) {
                                auto site = position(block.cursor);
                                if (!truth) branch.iterations.erase(site);
                                else if (branch.iterations[site] == limits.max_loop_iterations) {
                                    cutoffs.insert("max_loop_iterations");
                                    continue;
                                } else ++branch.iterations[site];
                            }
                            enqueue(truth ? block.next : block.alternate, std::move(branch), stack);
                        }
                    }
                    continue;
                }
                if (block.event == Event::Leave) {
                    for (auto it = block.drop.rbegin(); it != block.drop.rend(); ++it)
                        state.drop(*it);
                    state.release();
                    if (block.function_exit && stack) {
                        auto caller = stack->caller;
                        caller.apply_exit(state,stack->writes,stack->call);
                        if (stack->standalone) {
                            caller.completed(position(stack->call,true));
                            caller.finish_expression();
                            caller.release();
                        }
                        if (!stack->parent && stack->standalone) observe(caller,"after",end_line(stack->call));
                        ++pops;
                        enqueue(stack->resume, std::move(caller), stack->parent);
                        continue;
                    }
                    if (!stack) {
                        if (variant && block.function_exit) state.verify_exit(end_line(block.cursor));
                        observe(state,block.function_exit?"exit":"scope",end_line(block.cursor));
                    }
                } else {
                    std::optional<PathState::CleanupPair> targets;
                    if (cleanup && !stack && block.event==Event::Statement && position(block.cursor)==cleanup->reset)
                        targets=state.cleanup_targets(*cleanup,block.cursor);
                    if (block.event == Event::Return) state.transfer_return(block.cursor);
                    else state.statement(block.cursor);
                    state.completed(position(block.cursor,true));
                    state.finish_expression();
                    state.release();
                    if (!stack && block.event==Event::Statement) {
                        auto line=end_line(block.cursor);
                        if (targets) if (auto focused=state.isolated_cleanup_pair(*targets)) {
                            using namespace json_output;
                            auto signature=obj({{"release_line",number(line)},{"observer_line",number(cleanup->check_line)},
                                {"unset_line",number(cleanup->unset_line)},{"key",quote(cleanup->key)},
                                {"parent_instance",number(targets->first.instance)},{"child_instance",number(targets->second.instance)},
                                {"input",state.input_model()}});
                            cleanup_coverage.insert(signature);
                            auto evidence=obj({{"site",signature},{"verdict",quote(focused->live_count()?"confirmed":"satisfied")},
                                {"lifetime",focused->lifetime_snapshot(line)}});
                            cleanup_points.insert(evidence);
                            if (variant) variant->cleanup_replays.insert(evidence);
                            state.cleanup_sample=cleanup->snapshot;
                            focused->report("before_blackboard_cleanup",line,witnesses,diagnostics,recovery,
                                            repair ? &*repair : nullptr,true);
                        }
                        observe(state,"after",line);
                        if (limits.fenced_through && line==limits.fenced_through) continue;
                    }
                }
                if (block.next >= 0) enqueue(block.next, std::move(state), stack);
            } catch (const EmptyOwner& e) {
                if (!variant) throw;
                variant->fail("necessary_access","dereference",e.line,state.input_model(),"dereference of empty owner");
            } catch (const PathLimit& limit) {
                cutoffs.insert(Clock::now() >= deadline ? "analysis_timeout" : limit.what());
            } catch (const NoNormalReturn&) {
                if (variant) cutoffs.insert("variant has unmodeled or undefined termination");
                continue;
            }
        }
    } catch (const std::runtime_error& error) {
        limitation=error.what();
    }
    if (Clock::now() >= deadline) cutoffs.insert("analysis_timeout");
    if (limitation.empty() && !cutoffs.empty()) limitation = *cutoffs.begin();
    if (limitation.empty() && smt && !smt->undefined.empty()) limitation="reachable undefined behavior";
    if (limitation.empty() && !diagnostics.notes().empty()) limitation="opaque effects at boundary";
    const bool complete_exploration=limitation.empty();
    if (!observed && limitation.empty()) limitation="no observed release boundary";

    if (variant) {
        if (limits.board_impl && complete_exploration && board_observations!=variant->expected_board_observations)
            variant->reason="Blackboard business observation coverage changed";
        if(complete_exploration && signal_coverage!=variant->expected_signals)
            variant->fail("required_delivery","signal_callback",0,"{}","input or required callback delivery changed");
        if (complete_exploration && cleanup_coverage!=variant->expected_cleanup)
            variant->reason="automatic cleanup target or observation not covered";
        variant->states=steps;
        variant->queries=queries;
        variant->cutoffs=cutoffs;
        variant->boundaries=std::move(recovery.snapshots);
        variant->recovery=recovery.results(complete_exploration);
        if (!complete_exploration) variant->reason=limitation;
        else if (!variant->failures.empty()) variant->status="REJECTED";
        else if (!observed || !variant->exits || !recovery.covered()) variant->reason="release boundary or contract target not covered";
        else {
            for (auto& rule:variant->rules)
                if ((rule.kind=="live_before" || rule.kind=="return_after") && !variant->reached.count(rule.id))
                    variant->reason="required access site not reached: "+rule.id;
            if (variant->reason.empty()) variant->status="VERIFIED_WITHIN_BOUNDS";
        }
        return;
    }
    std::optional<VariantCheck> verification;
    std::optional<CegisSearch> synthesis;
    if (limits.verify) {
        auto& v=verification.emplace();
        v.expected_cleanup=cleanup_coverage;
        v.expected_signals=signal_coverage;
        v.expected_board_observations=board_observations;
        v.all=limits.include_rooted_cycles.value_or(false);
        v.read_rules(limits.behavior_file,name(entry_function));
        unsigned remaining=limits.max_states-static_cast<unsigned>(admitted);
        const auto coverage=caches && limitation.empty()
            ? std::string{} : RepairTrace(entry_function,true,false,nullptr,summarize_loops).limitation;
        auto verify=[&](VariantCheck& candidate,unsigned round) {
            auto rerun_limits=limits;
            rerun_limits.max_states=remaining;
            if (!limits.dump_smt.empty())
                rerun_limits.dump_smt/=round ? "variant-"+std::to_string(round) : "variant";
            ControlFlow().run(entry_function,body,rerun_limits,boundary,json,start,&candidate);
            remaining-=static_cast<unsigned>(candidate.states);
            if (!coverage.empty()) {
                candidate.status="UNVERIFIED";
                if (candidate.reason.empty()) candidate.reason=coverage;
            }
        };
        if (limits.cegis) {
            synthesis.emplace();
            synthesis->run(*repair,v,name(entry_function),limitation,limits,deadline,verify);
        } else {
            if (limits.joint_repair) repair->solve(limitation.empty(),limitation,deadline,limits.solver_timeout_ms,true);
            v.origin=limits.candidate_file.empty() ? "maxsmt" : "supplied";
            if (!limits.candidate_file.empty()) v.selected=repair->load_selection(limits.candidate_file);
            else v.selected.insert(repair->selection().begin(),repair->selection().end());
            if (!limitation.empty()) v.reason="original: "+limitation;
            else if (limits.candidate_file.empty() && v.selected.empty()) {
                v.reason=repair->status();
                if (v.reason=="no_observed_cycles") v.status="NOT_APPLICABLE";
            } else verify(v,0);
        }
    } else if (repair) repair->solve(limitation.empty(),limitation,deadline,limits.solver_timeout_ms,limits.propose_only);

    // One source cycle at a boundary needs only its strongest witness.
    for (const auto& item : witnesses)
        if (item.first.compare(0, 7, "strong ") == 0)
            witnesses.erase("possible " + item.first.substr(7));
    if (json) {
        using namespace json_output;
        auto timing=obj({{"path_queries",number(limits.profile->path_queries)},
            {"optimization_queries",number(limits.profile->optimization_queries)},{"solver_us",number(limits.profile->microseconds())}});
        if (limits.independent_guards) {
            std::cout<<obj({{"experiment",quote("independent_guards")},{"entry",quote(name(entry_function))},
                {"analysis_status",quote(limitation.empty() ? "complete" : "inconclusive")},
                {"limitation",limitation.empty()?"null":quote(limitation)},{"boundary_reached",observed?"true":"false"},
                {"experimental_retained",diagnostics.retained_seen?"true":"false"},
                {"explored_states",number(steps)},{"predicate_queries",number(queries)},{"solver_profile",timing}})<<"\n";
            return;
        }
        std::vector<std::string> records, reasons, undefined;
        if (smt) for (const auto& [site,model] : smt->undefined) {
            std::vector<std::pair<std::string,std::string>> inputs(model.begin(),model.end());
            undefined.push_back(obj({{"line",number(site.first)},{"reason",quote(site.second)},{"witness",obj(inputs)}}));
        }
        for (const auto& reason : cutoffs) reasons.push_back(quote(reason));
        for (const auto& item : diagnostics.records) records.push_back(item.first);
        std::vector<std::pair<std::string,std::string>> report{{"entry", quote(name(entry_function))}, {"source", quote(diagnostics.source)},
            {"engine",quote("symbolic")},{"explored_states",number(steps)},{"predicate_queries",number(queries)},
            {"analysis_status",quote(limitation.empty() ? "complete" : "inconclusive")},
            {"limitation",limitation.empty() ? "null" : quote(limitation)},
            {"solver_profile",timing},{"merged_branches",number(merged)},{"execution_model",quote("explicit_stack")},{"constraint_backend",quote(smt ? "smt" : "interval")},
            {"undefined_behavior",array(undefined)},{"smt_statistics",smt ? obj({{"sat",number(smt->sat)},{"unsat",number(smt->unsat)},
                {"reused_sat",number(smt->reused_sat)},{"pruned_by_core",number(smt->pruned_by_core)},{"unknown",number(smt->unknown)},{"timeout",number(smt->timeouts)},
                {"last_reason_unknown",quote(smt->last_unknown)},{"version",quote(Z3_get_full_version())}}) : "null"},
            {"limits",obj({{"max_call_depth",number(limits.max_call_depth)},{"max_loop_iterations",number(limits.max_loop_iterations)},
                           {"max_states",number(limits.max_states)},{"solver_timeout_ms",number(limits.solver_timeout_ms)},
                           {"analysis_timeout_s",number(limits.analysis_timeout_s)}})},
            {"cutoffs",array(reasons)},{"peak_call_depth",number(calls.peak)}, {"analysis_scope",quote(limits.fenced_through?"spdlog_fenced_prefix":"entry")},{"requested_boundary_line", boundary ? number(boundary) : "null"},
            {"constructor_bindings",array(std::vector<std::string>(factories.constructor_evidence.begin(),factories.constructor_evidence.end()))},{"degradations", array(diagnostics.notes())}, {"boundary_reached", observed ? "true" : "false"}, {"diagnostics", array(records)},
            {"spdlog_protocol",spdlog_entry?array({protocol_exits.begin(),protocol_exits.end()}):"[]"},{"blackboard_protocol",limits.board_impl?array({protocol_exits.begin(),protocol_exits.end()}):"[]"},{"joint_repair",limits.joint_repair ? repair->json() : "null"},
            {"cegis",synthesis ? synthesis->json() : "null"},
            {"repair_verification",verification ? verification->json() : "null"},
            {"recovery_contracts",array(recovery.results(complete_exploration))},
            {"signals2_protocol",array({signal_traces.begin(),signal_traces.end()})},{"automatic_release_points",array({cleanup_points.begin(),cleanup_points.end()})},{"release_boundaries",array({recovery.snapshots.begin(),recovery.snapshots.end()})},
            {"lifetime_snapshots",array({lifetime_snapshots.begin(),lifetime_snapshots.end()})},{"live_groups", numbers(live_counts)}, {"objects", number(allocated.size())},
            {"witnesses", number(witnesses.size())}, {"frame_pushes", number(pushes)}, {"frame_returns",number(pops)}};
        if (limits.loop_summary) report.emplace_back("summarized_loops",number(summarized));
        std::cout << obj(report) << "\n";
        return;
    }
    for (const auto& result:protocol_exits) std::cout<<(limits.board_impl?"Blackboard protocol: ":"spdlog protocol: ")<<result<<"\n";
    for (const auto& [site,note] : diagnostics.degraded) std::cout << note.second << "\n";
    if (!limitation.empty()) std::cout << "inconclusive: " << limitation << "\n";
    if (!observed) std::cout << "no observed release boundary\n";
    for (const auto& [witness, conditions] : witnesses)
        std::cout << witness << conditions << "\n";
    for (const auto& item : diagnostics.records) std::cout << item.second;
    recovery.print(complete_exploration);
    if (limits.joint_repair) repair->print();
    if (synthesis) std::cout<<"cegis "<<synthesis->status<<" "<<synthesis->reason<<"\n";
    if (verification) std::cout<<"repair-verification "<<verification->status<<" "<<verification->reason<<"\n";
    std::cout << "frame-pushes=" << pushes << " frame-returns=" << pops << "\n";
    if (boundary) {
        std::cout << "boundary@" << boundary << " live-groups:";
        for (size_t count : live_counts) std::cout << " " << count;
        std::cout << "\n";
    }
    std::cout << "objects=" << allocated.size()
              << " witnesses=" << witnesses.size() << "\n";
}

void analyze_entry(const std::string& source, const std::string& db, const std::string& entry,
                   Limits limits, unsigned boundary, bool json, Clock::time_point start) {
    auto args=flags(db,source);
    std::vector<const char*> cargs;
    for (auto& arg:args) cargs.push_back(arg.c_str());
    auto index=clang_createIndex(0,0);
    auto tu=clang_parseTranslationUnit(index,source.c_str(),cargs.data(),static_cast<int>(cargs.size()),nullptr,0,0);
    if (!tu) throw std::runtime_error("cannot parse translation unit");
    for (unsigned i=0;i<clang_getNumDiagnostics(tu);++i) {
        auto d=clang_getDiagnostic(tu,i);
        if (clang_getDiagnosticSeverity(d)>=CXDiagnostic_Error)
            throw std::runtime_error(str(clang_formatDiagnostic(d,clang_defaultDiagnosticDisplayOptions())));
        clang_disposeDiagnostic(d);
    }
    Cursor body=clang_getNullCursor(), entry_function=clang_getNullCursor();
    for (auto fn:children(clang_getTranslationUnitCursor(tu))) {
        if (fn.kind!=CXCursor_FunctionDecl || name(fn)!=entry ||
            !clang_Location_isFromMainFile(clang_getCursorLocation(fn))) continue;
        for (auto child:children(fn)) if (child.kind==CXCursor_CompoundStmt) {
            if (!clang_Cursor_isNull(body)) throw std::runtime_error("ambiguous entry");
            body=child;
            entry_function=fn;
        }
    }
    if (clang_Cursor_isNull(body)) throw std::runtime_error("entry definition not found: "+entry);
    {
        BlackboardImplementation board;
        Cursor api=board_api_header(body);
        if (!clang_Cursor_isNull(api) && (board_entry_observer(body,api) ||
            schedule_tokens(tu,clang_getFile(tu,source.c_str()),{},true)==0xfd0266eb9b8e89c3ULL)) {
            limits.board_impl=&board;
            try { load_board_implementation(board,index,db,api); }
            catch (const std::runtime_error& e) { board.limitation=e.what(); }
        }
        if (limits.exit_reset)
            synthesize_exit_reset(index,entry_function,body,source,cargs,limits,start);
        else ControlFlow().run(entry_function, body, limits, boundary, json, start);
    }
    clang_disposeTranslationUnit(tu);
    clang_disposeIndex(index);
}
