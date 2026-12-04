#pragma once

inline unsigned positive_number(const std::string& token) {
    unsigned n=0;
    auto r=std::from_chars(token.data(),token.data()+token.size(),n);
    if (r.ec!=std::errc{} || r.ptr!=token.data()+token.size() || !n)
        throw std::runtime_error("expected positive line or column: "+token);
    return n;
}

struct BusinessRule {
    std::string id, kind;
    std::set<int> values;
    unsigned allocation=0, line=0;
};

class VariantCheck {
public:
    std::set<std::string> selected, failures, boundaries, paths, locks;
    std::set<std::string> lost_liveness;
    std::set<std::string> expected_board_observations, board_replays, spdlog_replays;
    std::set<std::string> expected_cleanup, cleanup_replays, expected_signals, signal_replays;
    std::vector<BusinessRule> rules;
    std::set<std::string> reached;
    std::vector<std::string> recovery;
    std::string status="UNVERIFIED", reason, origin;
    bool all=false;
    std::set<std::string> cutoffs;
    size_t states=0, exits=0, queries=0;

    void read_rules(const fs::path& file,const std::string& entry) {
        if (file.empty()) return;
        std::ifstream in(file);
        if (!in) throw std::runtime_error("cannot open behavior contracts");
        std::set<std::string> ids;
        std::string row;
        while (std::getline(in,row)) {
            row=row.substr(0,row.find('#'));
            std::istringstream words(row);
            BusinessRule rule;
            std::string fn,token;
            if (!(words>>rule.id)) continue;
            if (!(words>>fn>>rule.kind) || !ids.insert(rule.id).second)
                throw std::runtime_error("invalid or duplicate behavior contract: "+rule.id);
            if (rule.kind=="live_before") {
                std::string alloc,site;
                if (!(words>>alloc>>site) || (words>>token)) throw std::runtime_error("expected allocation and access lines");
                rule.allocation=positive_number(alloc); rule.line=positive_number(site);
            } else if (rule.kind=="event_any" || rule.kind=="return_in" || rule.kind=="return_after") {
                if (rule.kind=="return_after") {
                    if (!(words>>token)) throw std::runtime_error("missing event line for "+rule.id);
                    rule.line=positive_number(token);
                }
                while (words>>token) {
                    int value=0;
                    auto parsed=std::from_chars(token.data(),token.data()+token.size(),value);
                    if (parsed.ec!=std::errc{} || parsed.ptr!=token.data()+token.size() ||
                        (rule.kind=="event_any" && value<=0)) throw std::runtime_error("invalid behavior rule value: "+token);
                    rule.values.insert(value);
                }
                if (rule.values.empty()) throw std::runtime_error("empty behavior rule: "+rule.id);
            } else throw std::runtime_error("unknown behavior rule: "+rule.kind);
            if (fn==entry) rules.push_back(std::move(rule));
        }
        if (!in.eof() || rules.empty()) throw std::runtime_error("missing behavior rules for "+entry);
    }
    void fail(const std::string& kind,const std::string& id,unsigned line,const std::string& input,
              const std::string& detail) {
        using namespace json_output;
        auto signature=obj({{"kind",quote(kind)},{"contract",quote(id)},{"line",number(line)},
                             {"witness",input},{"detail",quote(detail)}});
        failures.insert(signature);
        if (kind=="live_before") lost_liveness.insert(signature);
    }
    std::string json() const {
        using namespace json_output;
        std::vector<std::string> ids;
        for (auto& r:rules) ids.push_back(r.id);
        return obj({{"status",quote(status)},{"reason",reason.empty()?"null":quote(reason)},
            {"origin",quote(origin)},{"selected",strings({selected.begin(),selected.end()})},
            {"behavior_contracts",strings(ids)},{"states",number(states)},{"predicate_queries",number(queries)},
            {"cutoffs",strings({cutoffs.begin(),cutoffs.end()})},{"exit_paths",number(exits)},
            {"counterexamples",array({failures.begin(),failures.end()})},{"lock_reads",array({locks.begin(),locks.end()})},
            {"automatic_release_points",array({cleanup_replays.begin(),cleanup_replays.end()})},{"signals2_reexecution",array({signal_replays.begin(),signal_replays.end()})},{"spdlog_reexecution",array({spdlog_replays.begin(),spdlog_replays.end()})},{"blackboard_reexecution",array({board_replays.begin(),board_replays.end()})},{"paths",array({paths.begin(),paths.end()})},{"release_boundaries",array({boundaries.begin(),boundaries.end()})},
            {"recovery_contracts",array(recovery)}});
    }
};
