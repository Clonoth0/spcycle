#pragma once
#include "core/cursor.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>

namespace fs = std::filesystem;
using Context = std::vector<unsigned>;

using Clock = std::chrono::steady_clock;
struct SolverProfile {
    size_t path_queries=0, optimization_queries=0;
    Clock::duration elapsed{};
    template<class Check> auto measure(size_t& counter,Check check) {
        ++counter;
        auto start=Clock::now();
        auto result=check();
        elapsed+=Clock::now()-start;
        return result;
    }
    auto microseconds() const { return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count(); }
};
#include "summaries/library_summary.hpp"
struct BlackboardImplementation;
enum class SearchOrder { BreadthFirst, DepthFirst, Coverage };
struct Limits {
    std::shared_ptr<const LibrarySummaries> summaries;
    SearchOrder search = SearchOrder::BreadthFirst;
    bool learn_conflicts = true;
    bool reuse_models = true;
    bool state_merge = false;
    bool loop_summary = false;
    bool static_usage = true;
    bool generalize_repairs = true;
    bool exit_reset = false;
    const BlackboardImplementation* board_impl=nullptr;
    bool independent_guards=false, propose_only=false;
    std::shared_ptr<SolverProfile> profile=std::make_shared<SolverProfile>();
    bool smt = true;
    std::filesystem::path dump_smt, contracts_file, repair_cost;
    bool joint_repair=false, verify=false, cegis=false, replay_stdio=false, reuse_inputs=false;
    unsigned max_repair_iterations=16;
    fs::path candidate_file, behavior_file;
    std::optional<bool> include_rooted_cycles;
    unsigned fenced_through=0;
    unsigned max_call_depth = 16, max_loop_iterations = 5, max_states = 10000;
    unsigned solver_timeout_ms = 1000, analysis_timeout_s = 60;
};
struct PathLimit : std::runtime_error { using std::runtime_error::runtime_error; };
struct CallBounds {
    unsigned limit;
    size_t peak = 1;
    Context push(Context context, Cursor call) {
        if (context.size() + 1 >= limit) throw PathLimit("max_call_depth");
        context.push_back(position(call));
        peak = std::max(peak, context.size() + 1);
        return context;
    }
};
