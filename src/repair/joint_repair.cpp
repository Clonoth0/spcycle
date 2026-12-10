#include "engine/path_state.hpp"

void JointRepair::solve(bool complete,const std::string& limitation,Clock::time_point deadline,unsigned timeout_ms,bool propose,
           const Choices& blocked,const Choices& cores) {
    apply_usage();
    selected.clear(); optimum.reset(); reason.clear();
    if (!complete || opaque) {
        outcome="inconclusive"; reason=limitation.empty()?"opaque effects at repair boundary":limitation; return;
    }
    if (components.empty() && required_caches.empty() && required_protocol_fields.empty()) { outcome="no_observed_cycles"; optimum=0; return; }
    const bool changes_trace=!trace.limitation.empty();
    if (changes_trace && !propose) { outcome="requires_reexecution"; reason=trace.limitation; return; }

    z3::context ctx;
    z3::optimize opt(ctx);
    std::map<std::string,z3::expr> edit;
    std::optional<z3::optimize::handle> cost_goal;
    // One integer cost unit dominates every tie bit together. Keeping both
    // priorities in one MaxSMT objective also works on older Z3 releases.
    auto scale=ctx.int_val(1);
    for (const auto& item:fields) if (item.second.allowed) scale=(scale*2).simplify();
    auto bit=scale;
    const auto tie_scale=scale;
    // A borrow preference breaks equal primary costs. Explicit costs remain authoritative.
    const auto cost_scale=(scale*static_cast<int>(fields.size()+1)).simplify();
    auto encoded_cost=ctx.int_val(0);
    for (const auto& [id,f]:fields) {
        auto weak=ctx.bool_const(("edit_"+std::to_string(edit.size())).c_str());
        edit.emplace(id,weak);
        if (f.allowed) {
            bit=(bit/2).simplify();
            const bool borrow=static_uses.count(id) && static_uses.at(id).category=="LikelyBorrow";
            auto weight=(ctx.int_val(f.cost)*cost_scale-bit-(borrow ? tie_scale : ctx.int_val(0))).simplify();
            cost_goal=opt.add_soft(!weak,weight.to_string().c_str());
            encoded_cost=encoded_cost+z3::ite(weak,weight,ctx.int_val(0));
        } else opt.add(!weak);
    }
    // Every direct strong cache is independently sufficient to keep the observed object alive.
    for (const auto& id:required_caches) opt.add(edit.at(id));
    for (const auto& id:required_protocol_fields) opt.add(edit.at(id));
    // Exclude exactly one full assignment per independently reproduced failure.
    for (const auto& choice:blocked) {
        auto differs=ctx.bool_val(false);
        for (const auto& [id,v]:edit) if (fields.at(id).allowed)
            differs=differs || (choice.count(id) ? !v : v);
        opt.add(differs);
    }
    for (const auto& core:cores) {
        auto clause=ctx.bool_val(false);
        for (const auto& id:core) clause=clause || !edit.at(id);
        opt.add(clause);
    }
    size_t component_id=0;
    if (changes_trace) {
        // Original edges cannot exclude a cheaper, off-cycle control-flow edit.
        auto nonempty=ctx.bool_val(false);
        for (const auto& [id,v]:edit) nonempty=nonempty || v;
        opt.add(nonempty);
    } else for (const auto& arcs:components) {
        auto prefix="rank_"+std::to_string(component_id++)+"_";
        for (auto& [a,b,id]:arcs) {
            auto before=ctx.int_const((prefix+std::to_string(a)).c_str()) < ctx.int_const((prefix+std::to_string(b)).c_str());
            opt.add(id.empty()?before:edit.at(id)||before);
        }
    }
    auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
    if (remaining<=0) { outcome="inconclusive"; reason="analysis_timeout"; return; }
    z3::params params(ctx);
    params.set("timeout",static_cast<unsigned>(std::min<long long>(remaining,timeout_ms)));
    opt.set(params);
    auto result=profile.measure(profile.optimization_queries,[&]{return opt.check();});
    if (Clock::now()>=deadline) { outcome="inconclusive"; reason="analysis_timeout"; return; }
    if (result==z3::unknown) {
        outcome="inconclusive"; reason=Z3_optimize_get_reason_unknown(ctx,opt); return;
    }
    if (result==z3::unsat) { outcome=changes_trace ? "no_editable_proposal" : "no_structural_solution"; return; }
    auto model=opt.get_model();
    uint64_t cost=0;
    std::vector<std::string> choice;
    for (const auto& [id,f]:fields) if (model.eval(edit.at(id),true).is_true()) {
        cost+=f.cost;
        choice.push_back(id);
    }
    auto certified=[&](z3::optimize::handle h,const z3::expr& value) {
        return z3::eq(opt.lower(h).simplify(),value.simplify()) && z3::eq(opt.upper(h).simplify(),value.simplify());
    };
    if (!cost_goal || !certified(*cost_goal,model.eval(encoded_cost,true))) {
        outcome="inconclusive"; reason="optimization bounds did not close"; return;
    }
    selected=std::move(choice);
    if (changes_trace) { outcome="proposal_for_reexecution"; reason=trace.limitation; }
    else { optimum=cost; outcome="structural_optimum"; }
}
