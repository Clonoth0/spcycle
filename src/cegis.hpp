#pragma once

// A dedicated pipe carries one reply byte to each flushed JSON request. Only the
// external oracle executes native code. Waiting shares the original entry deadline.
inline std::string replay_reply(Clock::time_point deadline) {
    char reply=0;
    while (Clock::now()<deadline) {
#ifdef _WIN32
        HANDLE in=GetStdHandle(STD_INPUT_HANDLE);
        DWORD pending=0,read_count=0;
        if (!PeekNamedPipe(in,nullptr,0,nullptr,&pending,nullptr)) return "oracle_unavailable";
        if (!pending) { Sleep(5); continue; }
        if (!ReadFile(in,&reply,1,&read_count,nullptr) || read_count!=1) return "oracle_unavailable";
#else
        pollfd input{STDIN_FILENO,POLLIN,0};
        auto left=std::chrono::ceil<std::chrono::milliseconds>(deadline-Clock::now()).count();
        if (left<=0) break;
        auto ready=poll(&input,1,static_cast<int>(std::min<long long>(left,1000)));
        if (!ready || (ready<0 && errno==EINTR)) continue;
        if (ready<0 || read(STDIN_FILENO,&reply,1)!=1) return "oracle_unavailable";
#endif
        if (Clock::now()>=deadline) break;
        if (reply=='C') return "confirmed";
        if (reply=='M') return "mismatch";
        if (reply=='U') return "oracle_unknown";
        return "invalid_oracle_reply";
    }
    return "analysis_timeout";
}

class CegisSearch {
    JointRepair::Choices blocked, cores;
    std::vector<std::string> iterations,solver_results;
    std::set<std::string> confirmed_inputs;
    std::vector<std::string> solution;
    std::optional<uint64_t> cost;
public:
    std::string status="UNVERIFIED", reason;
    template<class Verify>
    void run(JointRepair& optimizer,VariantCheck& result,const std::string& entry,const std::string& limitation,
             const Limits& limits,Clock::time_point deadline,Verify verify) {
        using namespace json_output;
        const auto initial=result;
        for (unsigned round=1;round<=limits.max_repair_iterations;++round) {
            result=initial;
            result.origin="maxsmt-cegis";
            optimizer.solve(limitation.empty(),limitation,deadline,limits.solver_timeout_ms,true,blocked,cores);
            auto stage=optimizer.status();
            solver_results.push_back(obj({{"round",number(round)},{"status",quote(stage)},{"reason",quote(optimizer.limitation())}}));
            if (optimizer.selection().empty()) {
                if (stage=="no_structural_solution" || stage=="no_editable_proposal")
                    status="NO_REPAIR_IN_CURRENT_SPACE";
                else if (stage=="no_observed_cycles") status=result.status="NOT_APPLICABLE";
                reason=optimizer.limitation().empty() ? stage : optimizer.limitation();
                result.reason=reason;
                return;
            }
            result.selected.insert(optimizer.selection().begin(),optimizer.selection().end());
            std::vector<std::string> feedback;
            std::vector<std::string> core_feedback;
            auto replay=[&](const std::string& counterexample,bool reused,const std::set<std::string>& fields,
                            std::vector<std::string>& receipts) {
                auto request=obj({{"type",quote("replay_request")},{"round",number(round)},{"entry",quote(entry)},
                    {"selected",strings({fields.begin(),fields.end()})},{"fields",strings(optimizer.names_for(fields))},
                    {"counterexample",counterexample},{"previous_input",reused?"true":"false"}});
                std::string reply="replay_required";
                if (limits.replay_stdio) {
                    std::cout<<request<<"\n"<<std::flush;
                    reply=replay_reply(deadline);
                }
                receipts.push_back(obj({{"request",request},{"reply",quote(reply)}}));
                return reply;
            };
            bool exclude=false;
            std::optional<std::string> monotone_failure;
            if (limits.reuse_inputs) for (auto& failure:confirmed_inputs) {
                if (replay(failure,true,result.selected,feedback)=="confirmed") {
                    exclude=true; result.status="REJECTED"; result.failures.insert(failure);
                    result.reason="native replay of previous counterexample";
                    break;
                }
            }
            if (!exclude) {
                verify(result,round);
                if (result.status=="REJECTED") {
                    for (auto& failure:result.failures) {
                        auto reply=replay(failure,false,result.selected,feedback);
                        if (reply=="confirmed") {
                            confirmed_inputs.insert(failure);
                            if (limits.generalize_repairs && optimizer.monotone_liveness() &&
                                result.lost_liveness.count(failure)) monotone_failure=failure;
                            exclude=true; break;
                        }
                        reason=reply;
                        if (reply!="mismatch") break;
                    }
                }
            }
            std::set<std::string> core;
            if (monotone_failure) {
                core=result.selected;
                for (const auto& id:result.selected) {
                    if (core.size()==1 || Clock::now()>=deadline) break;
                    auto trial=initial;
                    trial.selected=core;
                    trial.selected.erase(id);
                    verify(trial,round);
                    if (trial.status=="REJECTED" && trial.lost_liveness.count(*monotone_failure) &&
                        replay(*monotone_failure,false,trial.selected,core_feedback)=="confirmed")
                        core=std::move(trial.selected);
                }
            }
            iterations.push_back(obj({{"round",number(round)},{"selected",strings(optimizer.selection())},
                {"fields",strings(optimizer.selected_names())},{"cost",number(optimizer.selected_cost())},
                {"verification",result.json()},{"feedback",array(feedback)},
                {"conflict_core",strings({core.begin(),core.end()})},{"core_replays",array(core_feedback)},{"blocked",exclude?"true":"false"}}));
            if (exclude) {
                if (core.empty()) blocked.push_back(result.selected);
                else cores.push_back(std::move(core));
                reason.clear();
                if (round==limits.max_repair_iterations) { status="ITERATION_LIMIT"; reason="max_repair_iterations"; return; }
                continue;
            }
            if (result.status=="VERIFIED_WITHIN_BOUNDS") {
                status=result.status; solution=optimizer.selection(); cost=optimizer.selected_cost();
            } else if (reason.empty()) reason=result.reason;
            return;
        }
    }
    std::string json() const {
        using namespace json_output;
        return obj({{"status",quote(status)},{"reason",reason.empty()?"null":quote(reason)},
            {"selected",strings(solution)},{"minimum_verified_cost",cost?std::to_string(*cost):"null"},
            {"blocking_clauses",number(blocked.size()+cores.size())},{"solver_checks",array(solver_results)},{"iterations",array(iterations)}});
    }
};
