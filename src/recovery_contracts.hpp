#pragma once

struct Deadline {
    std::string event;
    unsigned line;
    bool matches(const std::string& actual,unsigned at) const {
        return event==actual && (event=="exit" || line==at);
    }
};

struct RecoveryContract {
    std::string id;
    unsigned allocation_line=0, column=0;
    Deadline deadline{"exit",0};
    bool inferred=false;
    bool reached=false, matched=false, violation=false, uncertain=false, discharged=false;

    bool factory_call=false;
    std::string allocation_file;

    bool selects(const OwnerGroup& group,const Diagnostics& diag) const {
        if (inferred) return true;
        if (factory_call && !group.factory_call) return false;
        auto loc=factory_call ? diag.main_location(*group.factory_call) : diag.allocation_location(group);
        CXFile file;
        unsigned line,col;
        clang_getExpansionLocation(loc,&file,&line,&col,nullptr);
        return line==allocation_line && (!column || col==column) && diag.matches_file(file,allocation_file);
    }

    std::string verdict(bool complete) const {
        if (!complete || uncertain) return "inconclusive";
        if (!reached) return "unreached";
        if (!matched) return "no_target";
        if (violation) return "confirmed";
        return discharged ? "satisfied" : "exempt";
    }
};

// Whitespace-delimited records: id entry release_by allocation_line[:column] deadline.
inline std::vector<RecoveryContract> read_contracts(const fs::path& path,const std::string& entry) {
    if (path.empty()) return {{"local_exit",0,0,{"exit",0},true}};
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open contracts file: "+path.u8string());
    std::vector<RecoveryContract> selected;
    std::set<std::string> ids;
    std::string line;
    for (unsigned row=1;std::getline(input,line);++row) {
        if (row==1 && line.compare(0,3,"\xef\xbb\xbf")==0) line.erase(0,3);
        auto comment=line.find('#');
        if (comment!=std::string::npos) line.erase(comment);
        std::istringstream fields(line);
        RecoveryContract c;
        std::string function,rule,selector,when,extra;
        if (!(fields>>c.id)) continue;
        if (!(fields>>function>>rule>>std::quoted(selector,'"','\0')>>when) || fields>>extra || rule!="release_by")
            throw std::runtime_error("invalid recovery contract on line "+std::to_string(row));
        if (!ids.insert(c.id).second) throw std::runtime_error("duplicate contract id: "+c.id);
        if (selector.rfind("factory-call:",0)==0) {
            c.factory_call=true;
            selector.erase(0,13);
        } else if (selector.rfind("file:",0)==0) {
            auto at=selector.rfind('@');
            if (at==std::string::npos || at<=5) throw std::runtime_error("expected file:path@line[:column]");
            auto target=path.parent_path()/fs::u8path(selector.substr(5,at-5));
            c.allocation_file=fs::absolute(target).lexically_normal().u8string();
            selector.erase(0,at+1);
        }
        auto split=selector.find(':');
        c.allocation_line=positive_number(selector.substr(0,split));
        if (split!=std::string::npos) c.column=positive_number(selector.substr(split+1));
        if (when!="exit") {
            split=when.find(':');
            auto kind=when.substr(0,split);
            if (split==std::string::npos || (kind!="after" && kind!="scope"))
                throw std::runtime_error("invalid contract deadline: "+when);
            c.deadline={kind,positive_number(when.substr(split+1))};
        }
        if (function==entry) selected.push_back(c);
    }
    if (!input.eof()) throw std::runtime_error("cannot read contracts file");
    if (selected.empty()) throw std::runtime_error("no contracts for entry "+entry);
    return selected;
}

struct ObjectAtBoundary {
    bool alive=false, known_root=false, possible_root=false, core=false;
    std::vector<std::string> roots, cycle_paths;

    std::string ownership() const {
        if (!alive) return "released";
        if (known_root) return "rooted";
        if (possible_root) return "unknown_external";
        if (core) return "rootless_cycle";
        if (!cycle_paths.empty()) return "indirectly_retained";
        return "unexplained";
    }
};

// A BFS from each source retains a shortest representative path. A descendant
// can have several retaining SCCs, and can independently have an external root.
class RetentionGraph {
    const OwnershipGraph& graph;
    std::vector<std::vector<size_t>> outgoing;
    template<class Visitor>
    void trace(const std::vector<size_t>& sources,Visitor visit) {
        size_t missing=graph.nodes.size();
        std::vector<size_t> parent(missing,missing);
        std::deque<size_t> todo;
        for (auto n:sources) { parent[n]=n; todo.push_back(n); }
        while (!todo.empty()) {
            auto n=todo.front(); todo.pop_front();
            std::vector<size_t> path;
            for (auto p=n;;p=parent[p]) {
                path.push_back(graph.nodes[p].instance);
                if (parent[p]==p) break;
            }
            std::reverse(path.begin(),path.end());
            visit(objects[n],path);
            for (auto dest:outgoing[n]) if (parent[dest]==missing) {
                parent[dest]=n;
                todo.push_back(dest);
            }
        }
    }
public:
    std::vector<ObjectAtBoundary> objects;
    std::vector<std::string> cores;
    explicit RetentionGraph(const OwnershipGraph& view)
        : graph(view),outgoing(view.nodes.size()),objects(view.nodes.size()) {
        using namespace json_output;
        for (auto& o:objects) o.alive=true;
        for (const auto& arc:view.arcs) outgoing[arc.from].push_back(arc.to);
        for (const auto& component:view.cores) {
            std::vector<size_t> ids;
            for (auto n:component) { objects[n].core=true; ids.push_back(view.nodes[n].instance); }
            std::sort(ids.begin(),ids.end());
            auto core=numbers(ids);
            cores.push_back(core);
            trace(component,[&](ObjectAtBoundary& o,const auto& path){
                o.cycle_paths.push_back(obj({{"core",core},{"path",numbers(path)}}));
            });
        }
    }
    void add_root(const OwnerGroup& group,const std::string& kind,const std::string& location) {
        using namespace json_output;
        trace({graph.ids.at(group)},[&](ObjectAtBoundary& o,const auto& path) {
            if (kind=="possible_external") o.possible_root=true;
            else o.known_root=true;
            o.roots.push_back(obj({{"kind",quote(kind)},{"location",location},{"path",numbers(path)}}));
        });
    }
};

class RecoveryChecks {
    std::vector<RecoveryContract> contracts;
public:
    std::set<std::string> snapshots;
    explicit RecoveryChecks(std::vector<RecoveryContract> rules):contracts(std::move(rules)) {}
    bool observes(const std::string& event,unsigned line) const {
        return std::any_of(contracts.begin(),contracts.end(),[&](const auto& c){return c.deadline.matches(event,line);});
    }
    void observe(const std::string& event,unsigned line,const OwnershipGraph& view,
                 const std::set<OwnerGroup>& allocated,const Slots& locals,const Slots& statics,const Value& returned,unsigned return_site,
                 const std::set<OwnerGroup>& outer,const Escapes& escaped,const Diagnostics& diag,
                 const std::string& model,VariantCheck* variant) {
        using namespace json_output;
        RetentionGraph facts(view);
        for (const auto& [slot,v]:locals) if (v.group) facts.add_root(*v.group,"local",diag.at(slot_offset(slot)));
        for (const auto& [slot,v]:statics) if (v.group) facts.add_root(*v.group,"static_local",diag.at(slot_offset(slot)));
        if (returned.group) facts.add_root(*returned.group,"return",diag.at(return_site));
        for (const auto& root:outer) facts.add_root(root,"caller",diag.allocation(root));
        for (const auto& [site,targets]:escaped)
            for (const auto& target:targets) facts.add_root(target,"possible_external",diag.at(site));
        struct AtDeadline {
            RecoveryContract& contract;
            std::vector<size_t> released,late,exempt,unknown;
        };
        std::vector<AtDeadline> due;
        for (auto& c:contracts) if (c.deadline.matches(event,line)) {
            c.reached=true;
            due.push_back({c,{},{},{},{}});
        }
        std::vector<std::string> objects,checks;
        const ObjectAtBoundary dead;
        for (const auto& g:allocated) {
            auto it=view.ids.find(g);
            const auto& o=it==view.ids.end() ? dead : facts.objects[it->second];
            objects.push_back(obj({{"instance",number(g.instance)},{"allocation",diag.allocation(g)},
                {"factory_call",g.factory_call ? diag.at(*g.factory_call) : "null"},
                {"ownership",quote(o.ownership())},{"cycle_member",o.core?"true":"false"},
                {"roots",array(o.roots)},{"retaining_cycles",array(o.cycle_paths)}}));
            for (auto& evaluation:due) {
                auto& c=evaluation.contract;
                if (!c.selects(g,diag)) continue;
                c.matched=true;
                if (!escaped.empty() || o.ownership()=="unexplained") {
                    evaluation.unknown.push_back(g.instance); c.uncertain=true;
                } else if (!o.alive) {
                    evaluation.released.push_back(g.instance); c.discharged=true;
                } else if (c.inferred && o.known_root) {
                    evaluation.exempt.push_back(g.instance);
                } else {
                    evaluation.late.push_back(g.instance); c.violation=true;
                    if (variant) variant->fail("release_by",c.id,line,model,"instance "+std::to_string(g.instance)+" live at deadline");
                }
            }
        }
        for (const auto& e:due) checks.push_back(obj({{"id",quote(e.contract.id)},
            {"released",numbers(e.released)},{"live_at_deadline",numbers(e.late)},
            {"permitted_root",numbers(e.exempt)},{"uncertain",numbers(e.unknown)}}));
        std::vector<std::string> edges;
        for (const auto& a:view.arcs)
            edges.push_back(obj({{"from",number(view.nodes[a.from].instance)},{"to",number(view.nodes[a.to].instance)},
                {"field",quote(a.edge.field)},{"field_id",quote(a.field)},{"write",diag.location(a.edge.write_location)}}));
        snapshots.insert(obj({{"event",quote(event)},{"line",number(line)},{"witness",model},
            {"opaque",escaped.empty()?"false":"true"},{"cycle_cores",array(facts.cores)},
            {"objects",array(objects)},{"strong_edges",array(edges)},{"checks",array(checks)}}));
    }
    std::vector<std::string> results(bool complete) const {
        using namespace json_output;
        std::vector<std::string> out;
        for (const auto& c:contracts) out.push_back(obj({{"id",quote(c.id)},
            {"basis",quote(c.inferred?"non_escaping_local_exit":"explicit_release_by")},
            {"allocation_line",c.inferred?"null":number(c.allocation_line)},
            {"selector_kind",quote(c.inferred?"inferred":c.factory_call?"factory_call":"allocation")},
            {"allocation_file",c.allocation_file.empty()?"null":quote(c.allocation_file)},
            {"allocation_column",c.column?number(c.column):"null"},
            {"deadline",quote(c.deadline.event)},{"deadline_line",c.deadline.line?number(c.deadline.line):"null"},
            {"deadline_reached",c.reached?"true":"false"},{"target_matched",c.matched?"true":"false"},
            {"complete",complete && !c.uncertain?"true":"false"},{"verdict",quote(c.verdict(complete))}}));
        return out;
    }
    bool covered() const {
        return std::all_of(contracts.begin(),contracts.end(),[](const auto& c){
            return c.reached && (c.inferred || c.matched) && !c.uncertain;
        });
    }
    void print(bool complete) const {
        for (const auto& c:contracts) std::cout<<"recovery "<<c.id<<" "<<c.verdict(complete)<<"\n";
    }
};
