#pragma once
#include "repair_trace.hpp"

struct RepairField {
    Cursor declaration;
    unsigned cost;
    bool allowed;
};

// One Boolean edit per declaration; each concrete SCC has private order variables.
// The residual graph is acyclic iff its remaining edges admit a topological order.
class JointRepair {
    using Arc=std::tuple<size_t,size_t,std::string>;
    using Component=std::vector<Arc>;
    SolverProfile& profile;
    RepairTrace trace;
    std::map<std::string,RepairField> fields;
    std::set<Component> components;
    Diagnostics* usage_source;
    std::map<std::string,FieldUsage> static_uses;
    void apply_usage() {
        if (!usage_source || cache_model) return;
        for (auto& [id,field]:fields) {
            if (static_uses.count(id)) continue;
            auto use=usage_source->field_usage(field.declaration);
            if (use.category=="MustOwn") field.allowed=false;
            static_uses.emplace(id,std::move(use));
        }
    }
    const CacheModel* cache_model;
    std::set<std::string> required_caches, required_protocol_fields;
    std::set<std::string> evidence;
    bool opaque=false;
    const bool closed_space, include_rooted;
    std::string outcome,reason;
    std::vector<std::string> selected;
    std::optional<uint64_t> optimum;
    static unsigned parse_number(const std::string& value) {
        unsigned n=0;
        auto r=std::from_chars(value.data(),value.data()+value.size(),n);
        if (r.ec!=std::errc{} || r.ptr!=value.data()+value.size())
            throw std::runtime_error("invalid unsigned repair cost or count: "+value);
        return n;
    }
    void policy(const fs::path& path) {
        std::ifstream in(path);
        if (!in) throw std::runtime_error("cannot open repair cost file: "+path.u8string());
        std::set<std::string> configured;
        std::string line;
        for (unsigned row=1;std::getline(in,line);++row) {
            if (row==1 && line.compare(0,3,"\xef\xbb\xbf")==0) line.erase(0,3);
            // Clang USRs may themselves contain '#'.
            for (size_t i=0;i<line.size();++i) if (line[i]=='#' && (i==0 || line[i-1]==' ' || line[i-1]=='\t')) {
                line.erase(i); break;
            }
            std::istringstream tokens(line);
            std::string op,selector,first,second,extra;
            if (!(tokens>>op)) continue;
            if (!(tokens>>selector) || (op!="allow" && op!="sites" && op!="forbid") ||
                (op!="forbid" && !(tokens>>first)) || (op=="sites" && !(tokens>>second)) || tokens>>extra)
                throw std::runtime_error("invalid repair policy on line "+std::to_string(row));
            uint64_t cost=1;
            if (op=="allow") cost=parse_number(first);
            if (op=="sites") cost+=parse_number(first)+5ULL*parse_number(second);
            if (!cost || cost>std::numeric_limits<unsigned>::max()) throw std::runtime_error("repair cost out of range");
            std::string match;
            for (auto& [id,decl]:trace.declarations) if (selector==id || selector==RepairTrace::qualified(decl)) {
                if (!match.empty()) throw std::runtime_error("ambiguous repair field: "+selector);
                match=id;
            }
            if (match.empty()) throw std::runtime_error("unknown shared_ptr repair field: "+selector);
            if (!configured.insert(match).second) throw std::runtime_error("duplicate repair field: "+selector);
            fields.insert_or_assign(match,RepairField{trace.declarations.at(match),static_cast<unsigned>(cost),op!="forbid"});
        }
        if (!in.eof()) throw std::runtime_error("cannot read repair cost file");
    }
public:
    JointRepair(Cursor entry,const fs::path& rules,bool all,SolverProfile& stats,const CacheModel* implementation=nullptr,
                Diagnostics* uses=nullptr,bool loops=false):profile(stats),trace(entry,false,false,nullptr,loops),usage_source(uses),cache_model(implementation),closed_space(!rules.empty()),include_rooted(all) {
        if (cache_model) {
            trace.used.clear();
            trace.declarations.clear();
            for (const auto& [id,candidate]:cache_model->protocol_fields) {
                trace.declarations.emplace(id,candidate.declaration);
                trace.used.insert(id);
            }
            if (cache_model->limitation.empty()) for (const auto& [site,e]:cache_model->effects) if (e.strong) {
                auto id=field_id(e.declaration);
                trace.declarations.emplace(id,e.declaration);
                trace.used.insert(id);
            }
        }
        for (auto& id:trace.used) fields.emplace(id,RepairField{trace.declarations.at(id),1,!closed_space});
        if (closed_space) policy(rules);
        if(cache_model) for(const auto& [id,p]:cache_model->protocol_fields)
            if(p.action=="must_own") fields.at(id).allowed=false;
    }
    void require_protocol_fields(const std::set<std::string>& ids) {
        required_protocol_fields.insert(ids.begin(),ids.end());
    }
    void require_caches(const std::set<std::string>& holders) {
        required_caches.insert(holders.begin(),holders.end());
    }
    void observe(const OwnershipGraph& graph,const std::set<OwnerGroup>& rooted,bool has_escape,
                 const std::string& event,unsigned line,const std::string& witness) {
        using namespace json_output;
        opaque|=has_escape;
        for (auto& core:graph.cores) {
            bool has_root=rooted.count(graph.nodes[core.front()])!=0;
            if (!include_rooted && has_root) continue;
            std::map<size_t,size_t> index;
            std::vector<size_t> instances;
            for (auto n:core) { index.emplace(n,instances.size()); instances.push_back(graph.nodes[n].instance); }
            Component arcs;
            std::vector<std::string> edges;
            for (const auto& a:graph.arcs) if (index.count(a.from) && index.count(a.to)) {
                std::string id;
                if (!clang_Cursor_isNull(a.edge.declaration) && pointer_kind(a.edge.declaration)=="shared_ptr") {
                    id=field_id(a.edge.declaration);
                    fields.try_emplace(id,RepairField{a.edge.declaration,1,!closed_space});
                }
                arcs.emplace_back(index.at(a.from),index.at(a.to),id);
                edges.push_back(obj({{"from",number(graph.nodes[a.from].instance)},{"to",number(graph.nodes[a.to].instance)},
                                     {"field_id",id.empty()?"null":quote(id)},{"write",Diagnostics::location(a.edge.write_location)}}));
            }
            std::sort(arcs.begin(),arcs.end());
            arcs.erase(std::unique(arcs.begin(),arcs.end()),arcs.end());
            components.insert(std::move(arcs));
            evidence.insert(obj({{"event",quote(event)},{"line",number(line)},{"witness",witness},
                                 {"rooted",has_root?"true":"false"},{"instances",numbers(instances)},{"edges",array(edges)}}));
        }
    }
    const std::vector<std::string>& selection() const { return selected; }
    const std::string& status() const { return outcome; }
    std::set<std::string> load_selection(const fs::path& path) const {
        std::ifstream in(path);
        if (!in) throw std::runtime_error("cannot open candidate file");
        std::set<std::string> ids;
        std::string token;
        while (in>>token) {
            std::string match;
            for (const auto& [id,d]:trace.declarations) if (id==token || RepairTrace::qualified(d)==token) {
                if (!match.empty()) throw std::runtime_error("ambiguous candidate: "+token);
                match=id;
            }
            auto f=fields.find(match);
            if (match.empty() || (closed_space && (f==fields.end() || !f->second.allowed)))
                throw std::runtime_error("unknown or forbidden candidate: "+token);
            if (!ids.insert(match).second) throw std::runtime_error("duplicate candidate: "+token);
        }
        if (!in.eof()) throw std::runtime_error("cannot read candidate file");
        return ids;
    }
    using Choices=std::vector<std::set<std::string>>;
    uint64_t selected_cost() const {
        uint64_t cost=0;
        for (auto& id:selected) cost+=fields.at(id).cost;
        return cost;
    }
    std::vector<std::string> selected_names() const {
        std::vector<std::string> names;
        for (const auto& id:selected) names.push_back(RepairTrace::qualified(fields.at(id).declaration));
        return names;
    }
    // The fixed-trace proof excludes field reads, expiry-dependent guards,
    // effectful destructors and opaque calls. Extra weakenings can only remove
    // strong edges on the same trace. A lost live_before target cannot revive.
    bool monotone_liveness() const { return !cache_model && trace.limitation.empty(); }
    std::vector<std::string> names_for(const std::set<std::string>& ids) const {
        std::vector<std::string> names;
        for (const auto& id:ids) names.push_back(RepairTrace::qualified(fields.at(id).declaration));
        return names;
    }
    const std::string& limitation() const { return reason; }
    void solve(bool complete,const std::string& limitation,Clock::time_point deadline,unsigned timeout_ms,bool propose=false,
               const Choices& blocked={},const Choices& cores={});
    std::string json() const {
        using namespace json_output;
        std::vector<std::string> candidates;
        for (const auto& [id,f]:fields) {
            auto edit_json=[](const CacheModel::TypeEdit& e) {
                return obj({{"file",quote(e.file)},{"byte_offset",number(e.offset)},
                            {"old",quote(e.original)},{"new",quote(e.replacement)}});
            };
            std::string rewrite="null", action="weaken";
            std::vector<std::string> uses;
            if (cache_model && cache_model->protocol_fields.count(id)) {
                const auto& candidate=cache_model->protocol_fields.at(id);
                action=candidate.action;
                for (const auto& use:candidate.uses) uses.push_back(edit_json(use));
            }
            if (cache_model && cache_model->rewrites.count(id)) {
                const auto& e=cache_model->rewrites.at(id);
                rewrite=edit_json(e);
            }
            candidates.push_back(obj({{"type_edit",rewrite},{"action",quote(action)},{"use_edits",array(uses)},{"field_id",quote(id)},
            {"field",quote(RepairTrace::qualified(f.declaration))},{"declaration",Diagnostics::location(clang_getCursorLocation(f.declaration))},
            {"static_usage",static_uses.count(id)?quote(static_uses.at(id).category):"null"},
            {"allowed",f.allowed?"true":"false"},{"cost",f.allowed?std::to_string(f.cost):"null"}}));
        }
        return obj({{"engine",quote("maxsmt")},{"scope",quote(cache_model?cache_model->scope:include_rooted?"all_observed_cycles":"observed_rootless_cycles")},{"status",quote(outcome)},
            {"fixed_trace",trace.limitation.empty()?"true":"false"},{"trace_limitation",trace.limitation.empty()?"null":quote(trace.limitation)},
            {"reason",reason.empty()?"null":quote(reason)},{"minimum_cost",optimum?std::to_string(*optimum):"null"},
            {"selected",strings(selected)},{"fields",array(candidates)},{"required_protocol_ids",strings({required_protocol_fields.begin(),required_protocol_fields.end()})},{"required_cache_ids",strings({required_caches.begin(),required_caches.end()})},{"graph_obligations",number(components.size())},
            {"evidence",array({evidence.begin(),evidence.end()})}});
    }
    void print() const {
        std::cout<<"joint-repair "<<outcome;
        if (optimum) std::cout<<" cost="<<*optimum;
        for (auto& id:selected) std::cout<<" "<<RepairTrace::qualified(fields.at(id).declaration);
        if (!reason.empty()) std::cout<<" ("<<reason<<")";
        std::cout<<"\n";
    }
};
