#include "engine/executor.hpp"
#include <charconv>
#include <iostream>
#include <map>

int execute(const std::vector<std::string>& argv) {
    std::string db, entry="main", source, format="text";
    const auto start = Clock::now();
    unsigned boundary = 0;
    Limits limits;
    const std::map<std::string,unsigned*> numeric{
        {"--spdlog-fenced-through",&limits.fenced_through},{"--max-call-depth",&limits.max_call_depth}, {"--max-loop-iterations",&limits.max_loop_iterations},
        {"--max-repair-iterations",&limits.max_repair_iterations}, {"--max-states",&limits.max_states}, {"--solver-timeout-ms",&limits.solver_timeout_ms},
        {"--analysis-timeout-s",&limits.analysis_timeout_s}, {"--boundary-line",&boundary}
    };
    for (size_t i=1; i<argv.size(); ++i) {
        auto arg=argv[i];
        if (arg=="--engine" && i+1<argv.size()) {
            if (argv[++i] != "symbolic") throw std::runtime_error("expected --engine symbolic");
        } else if (arg=="--constraint-engine" && i+1<argv.size()) {
            auto mode=argv[++i];
            if (mode!="interval" && mode!="smt") throw std::runtime_error("expected --constraint-engine interval or smt");
            limits.smt = mode=="smt";
        } else if (arg=="--library-summaries" && i+1<argv.size()) {
            limits.summaries=std::make_shared<LibrarySummaries>(fs::u8path(argv[++i]));
        } else if (arg=="--state-merge") {
            limits.state_merge=true;
        } else if (arg=="--loop-summary") {
            limits.loop_summary=true;
        } else if (arg=="--point-blocking") {
            limits.generalize_repairs=false;
        } else if (arg=="--no-model-reuse") {
            limits.reuse_models=false;
        } else if (arg=="--ignore-static-usage") {
            limits.static_usage=false;
        } else if (arg=="--no-conflict-learning") {
            limits.learn_conflicts=false;
        } else if (arg=="--search" && i+1<argv.size()) {
            const auto& order=argv[++i];
            if (order=="bfs") limits.search=SearchOrder::BreadthFirst;
            else if (order=="dfs") limits.search=SearchOrder::DepthFirst;
            else if (order=="coverage") limits.search=SearchOrder::Coverage;
            else throw std::runtime_error("expected --search bfs, dfs or coverage");
        } else if (arg=="--replay-stdio") {
            limits.replay_stdio=true;
        } else if (arg=="--reuse-counterexamples") {
            limits.reuse_inputs=true;
        } else if (arg=="--experiment-independent-guards") {
            limits.independent_guards=true;
        } else if (arg=="--propose-only") {
            limits.propose_only=true;
        } else if (arg=="--verify-repair") {
            limits.verify=true;
        } else if (arg=="--verify-fields" && i+1<argv.size()) {
            limits.candidate_file=fs::u8path(argv[++i]); limits.verify=true;
        } else if (arg=="--behavior-contracts" && i+1<argv.size()) {
            limits.behavior_file=fs::u8path(argv[++i]);
        } else if (arg=="--repair" && i+1<argv.size()) {
            auto method=argv[++i];
            if (limits.joint_repair || limits.exit_reset) throw std::runtime_error("duplicate --repair");
            if (method=="exit-reset") { limits.exit_reset=true; continue; }
            if (method!="maxsmt" && method!="maxsmt-cegis") throw std::runtime_error("expected maxsmt or maxsmt-cegis");
            limits.cegis=(method=="maxsmt-cegis");
            if (limits.cegis) limits.verify=true;
            limits.joint_repair=true;
        } else if (arg=="--repair-scope" && i+1<argv.size()) {
            auto scope=argv[++i];
            if (scope!="retained" && scope!="all") throw std::runtime_error("expected --repair-scope retained or all");
            limits.include_rooted_cycles=(scope=="all");
        } else if (arg=="--repair-cost" && i+1<argv.size()) {
            limits.repair_cost=fs::u8path(argv[++i]);
        } else if (arg=="--contracts" && i+1<argv.size()) {
            limits.contracts_file=fs::u8path(argv[++i]);
        } else if (arg=="--dump-smt" && i+1<argv.size()) {
            limits.dump_smt=fs::u8path(argv[++i]);
        } else if (auto it = numeric.find(arg); it != numeric.end() && i+1<argv.size()) {
            const auto& v=argv[++i];
            auto& n=*it->second;
            auto r=std::from_chars(v.data(),v.data()+v.size(),n);
            if (r.ec!=std::errc{} || r.ptr!=v.data()+v.size() || (!n && arg!="--max-loop-iterations"))
                throw std::runtime_error("invalid value for "+arg);
        } else if (arg=="--entry" && i+1<argv.size()) entry=argv[++i];
        else if (arg=="--format" && i+1<argv.size()) {
            format=argv[++i];
            if (format!="json" && format!="text") throw std::runtime_error("expected --format text or json");
        }
        else if (arg=="-p" && i+1<argv.size()) db=argv[++i];
        else if (arg.empty() || arg[0]=='-' || !source.empty()) throw std::runtime_error("invalid argument: "+arg);
        else source=arg;
    }
    if (limits.fenced_through) {
        if ((boundary && boundary!=limits.fenced_through) || limits.verify || limits.joint_repair ||
            limits.independent_guards || !limits.smt || format!="json")
            throw std::runtime_error("fenced spdlog prefixes require SMT JSON detection and a matching boundary");
        boundary=limits.fenced_through;
    }
    if (limits.independent_guards && (!limits.smt || limits.verify || limits.joint_repair || format!="json" || !limits.contracts_file.empty()))
        throw std::runtime_error("independent guards require SMT, JSON and detection only");
    if (limits.propose_only && (!limits.joint_repair || limits.verify))
        throw std::runtime_error("--propose-only requires --repair maxsmt without verification");
    if ((limits.replay_stdio || limits.reuse_inputs) && !limits.cegis)
        throw std::runtime_error("replay feedback requires --repair maxsmt-cegis");
    if (limits.replay_stdio && format!="json") throw std::runtime_error("--replay-stdio requires --format json");
    if (limits.cegis && !limits.candidate_file.empty()) throw std::runtime_error("--verify-fields and maxsmt-cegis are separate modes");
    if (limits.verify && !limits.joint_repair && limits.candidate_file.empty()) throw std::runtime_error("--verify-repair requires --repair maxsmt or --verify-fields");
    if (limits.exit_reset && (!limits.smt || format!="json" || boundary || limits.fenced_through ||
        limits.verify || limits.independent_guards || !limits.repair_cost.empty() || !limits.dump_smt.empty()))
        throw std::runtime_error("exit-reset requires SMT JSON at entry exit without a field-cost file or query dump");
    if (!limits.verify && !limits.exit_reset && !limits.behavior_file.empty()) throw std::runtime_error("--behavior-contracts requires verification");
    if (!limits.verify && !limits.joint_repair && !limits.exit_reset && limits.include_rooted_cycles.has_value()) throw std::runtime_error("--repair-scope requires --repair maxsmt");
    if (!limits.verify && !limits.joint_repair && !limits.repair_cost.empty()) throw std::runtime_error("--repair-cost requires --repair maxsmt");
    if (!limits.smt && !limits.dump_smt.empty()) throw std::runtime_error("--dump-smt requires --constraint-engine smt");
    if (source.empty() || db.empty()) throw std::runtime_error("usage: spcycle [--search bfs|dfs|coverage] [--no-conflict-learning] [--no-model-reuse] [--ignore-static-usage] [--point-blocking] [--state-merge] [--loop-summary] [--library-summaries PATH] [--max-repair-iterations N] [--replay-stdio] [--reuse-counterexamples] [--verify-repair | --verify-fields FILE] [--behavior-contracts FILE] [--repair maxsmt|maxsmt-cegis|exit-reset] [--repair-scope retained|all] [--repair-cost FILE] [--contracts FILE] [--constraint-engine interval|smt] [--dump-smt DIR] [--engine symbolic] [--max-states N] -p BUILD --entry NAME [--max-call-depth D] [--max-loop-iterations L] [--solver-timeout-ms MS] [--analysis-timeout-s S] [--boundary-line N] [--format text|json] SOURCE");
    analyze_entry(fs::absolute(fs::u8path(source)).u8string(), db, entry, limits, boundary, format=="json", start);
    return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i=0;i<argc;++i) args.push_back(fs::path(argv[i]).u8string());
#else
int main(int argc, char** argv) {
    std::vector<std::string> args(argv,argv+argc);
#endif
    try { return execute(args); }
    catch (const std::exception& e) { std::cerr << "spcycle: " << e.what() << "\n"; return 2; }
}
