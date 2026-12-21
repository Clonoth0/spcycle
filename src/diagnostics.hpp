#pragma once
#include "core/json_output.hpp"
#include "engine/ownership_graph.hpp"

// Graph indices are snapshot-local. Instance ordinals are stable along one path.
struct OwnershipGraph {
    std::vector<OwnerGroup> nodes;
    std::map<OwnerGroup,size_t> ids;
    std::vector<OwnershipArc> arcs;
    std::vector<std::vector<size_t>> cores;
    explicit OwnershipGraph(const std::map<OwnerGroup,Fields>& heap) {
        for (const auto& [group,fields] : heap) {
            ids.emplace(group,nodes.size());
            nodes.push_back(group);
        }
        for (const auto& [group,fields] : heap)
            for (const auto& [slot,edges] : fields)
                for (const auto& e : edges) arcs.push_back({ids.at(group),ids.at(e.target),
                    clang_Cursor_isNull(e.declaration) ? slot : field_id(e.declaration),e});
        cores=cyclic_components(nodes.size(),arcs);
    }
};

class Diagnostics {
    CXTranslationUnit tu;
    CXFile main_file;
    std::optional<UseIndex> use_index;
    struct Declaration {
        std::string label, location, uses;
        unsigned line;
        FieldUsage usage;
    };
    std::map<std::string, Declaration> declarations;

public:
    static std::string location(CXSourceLocation loc) {
        using namespace json_output;
        CXFile file;
        unsigned row, column;
        clang_getExpansionLocation(loc, &file, &row, &column, nullptr);
        return obj({{"file", quote(str(clang_getFileName(file)))},
                    {"line", number(row)}, {"column", number(column)}});
    }
    CXSourceLocation main_location(unsigned offset) const {
        return clang_getLocationForOffset(tu,main_file,offset);
    }
    std::string at(unsigned offset) const { return location(main_location(offset)); }
    bool matches_file(CXFile actual,const std::string& path) const {
        CXFile expected=path.empty() ? main_file : clang_getFile(tu,path.c_str());
        return actual && expected && clang_File_isEqual(actual,expected);
    }
    CXSourceLocation allocation_location(const OwnerGroup& obj) const {
        auto file=obj.allocation_file.empty() ? main_file : clang_getFile(tu,obj.allocation_file.c_str());
        return clang_getLocationForOffset(tu,file,obj.allocation);
    }
    std::string allocation(const OwnerGroup& obj) const { return location(allocation_location(obj)); }
private:
    const Declaration& declaration(const OwnershipArc& arc) {
        auto [it, inserted] = declarations.try_emplace(arc.field);
        if (!inserted) return it->second;
        Cursor decl = arc.edge.declaration;
        std::string label = name(decl);
        for (auto p = clang_getCursorSemanticParent(decl); !clang_Cursor_isNull(p) &&
             p.kind != CXCursor_TranslationUnit; p = clang_getCursorSemanticParent(p)) {
            if (!name(p).empty()) label = name(p) + "::" + label;
        }
        std::vector<std::string> uses;
        CXCursorAndRangeVisitor visitor{&uses, [](void* ctx, Cursor cursor, CXSourceRange range) {
            if (cursor.kind != CXCursor_FieldDecl)
                static_cast<std::vector<std::string>*>(ctx)->push_back(location(clang_getRangeStart(range)));
            return CXVisit_Continue;
        }};
        clang_findReferencesInFile(decl, main_file, visitor);
        std::sort(uses.begin(), uses.end());
        uses.erase(std::unique(uses.begin(), uses.end()), uses.end());
        it->second = {label, location(clang_getCursorLocation(decl)), json_output::array(uses), position(decl,true), field_usage(decl)};
        return it->second;
    }
public:
    std::string source;
    std::map<unsigned,std::pair<std::string,std::string>> degraded;
    std::vector<std::string> notes() const {
        std::vector<std::string> result;
        for (const auto& [site, note] : degraded) result.push_back(note.first);
        return result;
    }
    // Preserve separate reports when a different path leads to a different SCC.
    bool retained_seen=false;
    std::map<std::string, std::string> records;
    FieldUsage field_usage(Cursor field) {
        if (!use_index) use_index.emplace(tu);
        return use_index->analyze(field);
    }
    explicit Diagnostics(Cursor entry) : tu(clang_Cursor_getTranslationUnit(entry)) {
        clang_getExpansionLocation(clang_getCursorLocation(entry), &main_file, nullptr, nullptr, nullptr);
        source = str(clang_getFileName(main_file));
    }

    void collect(unsigned boundary, const OwnershipGraph& view,
                 const std::set<OwnerGroup>& rooted,
                 const std::map<unsigned,bool>& guards, const std::map<unsigned,std::string>& names,
                 const std::map<unsigned,IntegerDomain>& integers,
                 const std::map<std::string,std::string>* model, const std::vector<std::string>& path_formulas,
                 const Slots& locals, const Slots& statics, Value returned, const std::set<OwnerGroup>& outer_roots,
                 const Escapes& escaped, const std::set<OwnerGroup>& maybe_external) {
        using namespace json_output;
        for (const auto& [site, targets] : escaped) {
            auto loc = clang_getLocationForOffset(tu,main_file,site);
            auto callee = clang_getCursorReferenced(clang_getCursor(tu,loc));
            std::string label = name(callee);
            std::string reason = "opaque_call";
            std::string detail = "unknown callee may retain owners or change reachable state";
            degraded[site] = {obj({{"reason",quote(reason)},{"callee",quote(label)},
                                  {"location",at(site)},{"detail",quote(detail)}}),
                              reason + " " + label + " at " + at(site) + ": " + detail};
        }
        const auto& ids=view.ids;
        const auto& nodes=view.nodes;
        const auto& arcs=view.arcs;
        for (const auto& group : view.cores) {
            std::set<size_t> members(group.begin(), group.end());
            std::vector<OwnershipArc> internal;
            std::map<std::string,const Declaration*> fields;
            std::vector<std::string> objects, edges, candidates, reasons, conditions, roots;
            for (auto id : group) {
                const auto& handle = nodes[id];
                std::vector<std::string> context;
                for (auto site : handle.context) context.push_back(at(site));
                objects.push_back(obj({{"id", number(id)}, {"allocation", allocation(handle)}, {"instance",number(handle.instance)},
                                       {"context", array(context)}}));
            }
            bool unknown_root = maybe_external.count(nodes[group.front()]) != 0;
            if (unknown_root) reasons.push_back(quote("unknown_escape"));
            for (const auto& a : arcs) if (members.count(a.from) && members.count(a.to)) {
                internal.push_back(a);
                if (!clang_Cursor_isNull(a.edge.declaration)) fields[a.field] = &declaration(a);
                edges.push_back(obj({{"from", number(a.from)}, {"to", number(a.to)},
                    {"field_id", quote(a.field)}, {"source_subobject",strings(a.edge.source_path)},
                    {"stored_pointer",a.edge.stored ? obj({{"allocation_instance",number(a.edge.stored->allocation.instance)},
                        {"offset_bytes",number(a.edge.stored->offset)},{"subobject",strings(a.edge.stored->path)}}) : "null"}, {"write", location(a.edge.write_location)},
                    {"call_lines", numbers(a.edge.calls)}}));
            }
            for (const auto& [id,value] : guards)
                conditions.push_back(obj({{"parameter",quote(names.at(id))},{"value",value ? "true" : "false"}}));

            for (const auto& [id,domain] : integers) {
                std::vector<std::string> ranges;
                for (auto [lo,hi] : domain.ranges)
                    ranges.push_back(array({std::to_string(lo),std::to_string(hi)}));
                conditions.push_back(obj({{"parameter",quote(domain.name)},{"ranges",array(ranges)},
                    {"example_value",std::to_string(domain.ranges.front().first)}}));
            }
            // Work backwards from the SCC to identify the actual roots reaching it.
            bool external = rooted.count(nodes[group.front()]) != 0;
            if (external || unknown_root) {
                std::vector<std::vector<size_t>> pred(nodes.size());
                for (const auto& a : arcs) pred[a.to].push_back(a.from);
                auto upstream = members;
                auto work = group;
                while (!work.empty()) {
                    auto id = work.back(); work.pop_back();
                    for (auto p : pred[id]) if (upstream.insert(p).second) work.push_back(p);
                }
                for (const auto& [slot, value] : locals)
                    if (value.group && upstream.count(ids.at(*value.group)))
                        roots.push_back(obj({{"kind",quote("local")},{"location",at(slot_offset(slot))}}));
                for (const auto& [slot, value] : statics)
                    if (value.group && upstream.count(ids.at(*value.group)))
                        roots.push_back(obj({{"kind",quote("static_local")},{"location",at(slot_offset(slot))}}));
                if (returned.group && upstream.count(ids.at(*returned.group))) roots.push_back(obj({{"kind",quote("return")}}));
                for (const auto& [site, targets] : escaped)
                    for (const auto& target : targets) if (upstream.count(ids.at(target)))
                        roots.push_back(obj({{"kind",quote("possible_external")},{"call",at(site)},
                                             {"allocation",allocation(target)}}));
                for (const auto& root : outer_roots) if (upstream.count(ids.at(root)))
                    roots.push_back(obj({{"kind",quote("caller")},{"allocation",allocation(root)}}));
            }
            // Rank by remaining cyclic objects, with zero first. Equal scores
            // retain equal ranks; the declaration ID gives stable display order.
            std::vector<std::pair<size_t,std::string>> scores;
            for (const auto& [field,info] : fields) {
                if (unknown_root) break;
                size_t remaining = 0;
                for (const auto& residual : cyclic_components(nodes.size(), internal, field))
                    remaining += residual.size();
                scores.emplace_back(remaining, field);
            }
            std::sort(scores.begin(), scores.end());
            const std::string confidence = reasons.empty() ? "strong" : "possible";
            const std::string ownership = external ? "externally-held" : unknown_root ? "unknown-external" : "retained";
            retained_seen |= ownership=="retained";
            std::vector<std::string> suppressed;
            if (unknown_root) {
                for (const auto& [id, info] : fields)
                    suppressed.push_back(obj({{"field_id",quote(id)}, {"field",quote(info->label)},
                        {"declaration",info->location}, {"ownership_class",quote("Unknown")},
                        {"recommend_weak_ptr","false"}, {"reason",quote("unknown external owner")},
                        {"root_evidence",array(roots)}}));
            }
            std::ostringstream text;
            text << "SCC boundary@" << boundary << " " << confidence << " " << ownership
                 << " objects=" << group.size() << "\n";
            size_t rank = 1;
            for (size_t i = 0; i < scores.size(); ++i) {
                const auto& [remaining, field] = scores[i];
                if (i && remaining != scores[i-1].first) rank = i+1;
                auto& d = *fields.at(field);
                const std::string coverage = remaining ? "partial" : "all";
                const std::string reason = remaining ? "cycles remain after weakening this declaration"
                                                     : "weakening this declaration leaves the component acyclic";
                bool recommend = d.usage.category=="LikelyBorrow" && !remaining &&
                                 reasons.empty() && !external && escaped.empty();
                std::vector<std::string> evidence;
                for (const auto& e : d.usage.evidence)
                    evidence.push_back(obj({{"kind",quote(e.kind)}, {"reason",quote(e.reason)},
                                            {"location",location(e.location)}}));
                std::sort(evidence.begin(),evidence.end());
                evidence.erase(std::unique(evidence.begin(),evidence.end()),evidence.end());
                std::vector<std::string> released;
                if (recommend) {
                    // Simulate removal across the whole snapshot. Peeling
                    // zero-owner objects also releases their outgoing edges.
                    std::vector<size_t> incoming(nodes.size());
                    for (const auto& a : arcs) if (a.field!=field) ++incoming[a.to];
                    for (const auto& [id,v] : locals) if (v.group) ++incoming[ids.at(*v.group)];
                    for (const auto& [id,v] : statics) if (v.group) ++incoming[ids.at(*v.group)];
                    if (returned.group) ++incoming[ids.at(*returned.group)];
                    for (const auto& v : outer_roots) ++incoming[ids.at(v)];
                    std::vector<size_t> pending;
                    for (size_t n=0;n<nodes.size();++n) if (!incoming[n]) pending.push_back(n);
                    while (!pending.empty()) {
                        auto n=pending.back(); pending.pop_back();
                        released.push_back(obj({{"allocation",allocation(nodes[n])},
                                                {"object_id",number(n)}}));
                        for (const auto& a : arcs)
                            if (a.from==n && a.field!=field && !--incoming[a.to]) pending.push_back(a.to);
                    }
                    recommend = std::all_of(group.begin(),group.end(),
                                            [&](size_t n) { return incoming[n]==0; });
                }
                std::string decision;
                bool error_path = std::any_of(d.usage.evidence.begin(), d.usage.evidence.end(),
                    [](const UseEvidence& e){ return e.kind=="expired_error"; });
                if (recommend) decision = error_path ? "explicit failure before acceptance and full component release"
                                                      : "optional lifetime contract and full component release";
                else if (d.usage.category!="LikelyBorrow") decision = "ownership evidence: " + d.usage.category;
                else if (remaining) decision = "component still contains a strong cycle";
                else if (external || !escaped.empty()) decision = "external ownership requires review";
                else if (!reasons.empty()) decision = "cycle evidence is approximate";
                else decision = "some component objects remain alive after weakening";
                candidates.push_back(obj({{"rank",number(rank)}, {"field_id",quote(field)}, {"field",quote(d.label)},
                    {"declaration",d.location}, {"uses",d.uses}, {"coverage",quote(coverage)},
                    {"remaining_cyclic_objects",number(remaining)}, {"reason",quote(reason)},
                    {"ownership_class",quote(d.usage.category)}, {"use_evidence",array(evidence)},
                    {"recommend_weak_ptr",recommend ? "true" : "false"},
                    {"decision_reason",quote(decision)},
                    {"released_at_boundary",array(released)},
                    {"edit_guidance",recommend ? quote(error_path ? "Lock once for the full operation and preserve the explicit error path on expiration." : "Lock once for the full operation; skip on expiration as contracted.") : "null"},
                    {"requires_review","true"}}));
                std::set<unsigned> write_lines;
                for (const auto& a : internal) if (a.field == field) write_lines.insert(a.edge.line);
                text << "  #" << rank << " " << d.label << "@" << d.line << " " << coverage
                     << " remaining-cyclic-objects=" << remaining
                     << " writes=" << numbers(write_lines) << " " << d.usage.category
                     << (recommend ? " suggest weak_ptr" : "") << " (review)\n";
            }
            std::vector<std::pair<std::string,std::string>> values;
            if (model) values.assign(model->begin(),model->end());
            std::vector<std::string> formulas;
            for (const auto& f : path_formulas) formulas.push_back(quote(f));
            records.emplace(obj({{"witness",model ? obj(values) : "null"},{"smt_conditions",array(formulas)},{"boundary_line",number(boundary)}, {"confidence",quote(confidence)},
                {"ownership",quote(ownership)}, {"roots",array(roots)}, {"uncertainty",array(reasons)},
                {"conditions",array(conditions)}, {"objects",array(objects)}, {"edges",array(edges)},
                {"candidates",array(candidates)}, {"suppressed_candidates",array(suppressed)}}),text.str());
        }
    }
};
