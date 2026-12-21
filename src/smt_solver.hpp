#pragma once
#include "core/limits.hpp"
#include <fstream>
#include <deque>
#include <map>
#include <z3++.h>
#include "smt_integers.hpp"
#include "summaries/callback_protocol.hpp"

// A path owns only indices into the per-entry solver and one coherent model.
// Paths can be copied/forked without mutating assertions in sibling paths.
struct SmtPath {
    std::vector<size_t> assumptions;
    std::map<std::string, std::string> witness; // JSON bool or signed decimal
};

class SmtSolver {
    z3::context ctx;
    z3::solver solver{ctx};
    std::map<unsigned, z3::expr> parameters;
    std::map<unsigned, std::string> names;
    std::vector<z3::expr> formulas, selectors;
    std::map<unsigned, size_t> interned;
    std::filesystem::path dump_dir;
    unsigned timeout_ms;
    SolverProfile& profile;
    size_t sequence = 0;
    bool reuse_models;
    std::deque<z3::model> recent_models;

    std::optional<z3::model> satisfying_model(const SmtPath& path) const {
        for (const auto& model:recent_models) {
            const auto satisfied=[&](size_t id){ return model.eval(formulas.at(id),false).is_true(); };
            if (std::all_of(path.assumptions.begin(),path.assumptions.end(),satisfied)) return model;
        }
        return {};
    }
    bool learn_conflicts;
    // Selectors only gain immutable implications within this solver instance.
    std::map<unsigned,size_t> selector_index;
    std::vector<std::vector<size_t>> conflict_cores;

    void remember_conflict() {
        const auto proof=solver.unsat_core();
        std::vector<size_t> core;
        for (unsigned i=0;i<proof.size();++i) core.push_back(selector_index.at(proof[i].id()));
        std::sort(core.begin(),core.end());
        core.erase(std::unique(core.begin(),core.end()),core.end());
        conflict_cores.erase(std::remove_if(conflict_cores.begin(),conflict_cores.end(),
            [&](const auto& old){ return std::includes(old.begin(),old.end(),core.begin(),core.end()); }),
            conflict_cores.end());
        const auto slot=std::upper_bound(conflict_cores.begin(),conflict_cores.end(),core.size(),
            [](size_t size,const auto& item){return size<item.size();});
        conflict_cores.insert(slot,std::move(core));
        if (conflict_cores.size()>1024) conflict_cores.pop_back();
    }
    bool conflicts(const SmtPath& path) const {
        if (conflict_cores.empty()) return false;
        auto ids=path.assumptions;
        std::sort(ids.begin(),ids.end());
        for (const auto& core:conflict_cores) {
            if (core.size()>ids.size()) break;
            if (std::includes(ids.begin(),ids.end(),core.begin(),core.end())) return true;
        }
        return false;
    }

    std::map<unsigned,IntegerType> input_types;
    size_t version = 0;

public:
    unsigned reused_sat = 0, pruned_by_core = 0, sat = 0, unsat = 0, unknown = 0, timeouts = 0;
    std::string last_unknown;

    const bool independent_guards;
    SmtSolver(Cursor entry, unsigned timeout, const std::filesystem::path& dump,SolverProfile& stats,bool independent,bool learn=true,bool reuse=true)
        : dump_dir(dump), timeout_ms(timeout), profile(stats), reuse_models(reuse), learn_conflicts(learn), independent_guards(independent) {
        if (!dump_dir.empty()) std::filesystem::create_directories(dump_dir);
        for (int i = 0; i < clang_Cursor_getNumArguments(entry); ++i) {
            auto p = clang_Cursor_getArgument(entry,i);
            auto type = integer_type(p);
            if (!type) continue;
            auto label = name(p);
            if (label.empty()) continue;
            auto id = slot_id(p);
            auto sym = "input_" + std::to_string(id);
            parameters.emplace(id, type->boolean() ? ctx.bool_const(sym.c_str()) : ctx.bv_const(sym.c_str(),type->bits));
            input_types.emplace(id,*type);
            names.emplace(id,label);
        }
    }

    SmtPath initial() const {
        SmtPath path;
        for (const auto& [id, p] : parameters)
            path.witness[names.at(id)] = p.is_bool() ? "false" : "0";
        return path;
    }

    z3::expr boolean(bool value) { return ctx.bool_val(value); }
    z3::expr bits(uint64_t value,unsigned width) { return ctx.bv_val(value,width); }
    z3::expr current_thread_id(SmtPath& path,unsigned width) {
        // The synchronous sink runs in the caller's thread on this path.
        auto id=ctx.bv_const("spdlog_current_thread_id",width);
        append(path,id!=0);
        return id;
    }
    const ScalarEnv& inputs() const { return parameters; }
    std::map<std::pair<unsigned,std::string>,std::map<std::string,std::string>> undefined;
    std::optional<ScalarExpr> translate(Cursor c, const ScalarEnv& env, const ScalarEnv& results) {
        auto type = integer_type(c);
        if (!type) return {};
        auto parts = children(c);
        if (c.kind == CXCursor_ParenExpr || c.kind == CXCursor_UnexposedExpr ||
            c.kind == CXCursor_CStyleCastExpr || c.kind == CXCursor_CXXStaticCastExpr ||
            c.kind == CXCursor_CXXFunctionalCastExpr) {
            if (parts.size() != 1) return {};
            auto from = integer_type(parts[0]);
            auto x = translate(parts[0],env,results);
            if (!x || !from) return {};
            x->value = convert_integer(x->value,*from,*type);
            return x;
        }
        if (c.kind==CXCursor_MemberRefExpr && callback_protocol::message_field(c)) {
            auto it=env.find(position(c));
            if (it!=env.end()) return ScalarExpr{it->second,{}};
            return {};
        }
        if (c.kind==CXCursor_DeclRefExpr && clang_getCursorReferenced(c).kind==CXCursor_EnumConstantDecl)
            return ScalarExpr{bits(clang_getEnumConstantDeclValue(clang_getCursorReferenced(c)),type->bits),{}};
        if (c.kind == CXCursor_DeclRefExpr || c.kind == CXCursor_CallExpr) {
            const auto& table = c.kind == CXCursor_CallExpr ? results : env;
            auto id = c.kind == CXCursor_CallExpr ? position(c) : slot_id(clang_getCursorReferenced(c));
            auto it = table.find(id);
            if (it != table.end()) return ScalarExpr{it->second,{}};
            return {};
        }
        if (c.kind == CXCursor_IntegerLiteral || c.kind == CXCursor_CharacterLiteral || c.kind == CXCursor_CXXBoolLiteralExpr) {
            auto v = clang_Cursor_Evaluate(c);
            if (!v) return {};
            uint64_t n = clang_EvalResult_getAsUnsigned(v);
            clang_EvalResult_dispose(v);
            return ScalarExpr{type->boolean() ? ctx.bool_val(n != 0) : ctx.bv_val(n,type->bits),{}};
        }
        if (parts.size()==1 && c.kind == CXCursor_UnaryOperator) {
            auto x = translate(parts[0],env,results);
            if (!x) return {};
            auto v = x->value;
            switch (clang_getCursorUnaryOperatorKind(c)) {
            case CXUnaryOperator_LNot: x->value = !v; break;
            case CXUnaryOperator_Not: x->value = ~v; break;
            case CXUnaryOperator_Plus: break;
            case CXUnaryOperator_Minus:
                if (type->is_signed) x->checks.push_back({z3::bvneg_no_overflow(v),position(c,true),"signed_neg_overflow"});
                x->value = -v; break;
            default: return {};
            }
            return x;
        }
        if (parts.size()!=2 || c.kind != CXCursor_BinaryOperator) return {};
        auto a = translate(parts[0],env,results), b = translate(parts[1],env,results);
        if (!a || !b) return {};
        return binary_integer(clang_getCursorBinaryOperatorKind(c),*a,*b,*integer_type(parts[0]),
                              *integer_type(parts[1]),position(c,true));
    }

    void append(SmtPath& path, const z3::expr& formula) {
        auto [it, fresh] = interned.emplace(formula.id(),formulas.size());
        if (fresh) {
            formulas.push_back(formula);
            auto selector = "guard_" + std::to_string(it->second);
            selectors.push_back(ctx.bool_const(selector.c_str()));
            selector_index.emplace(selectors.back().id(),it->second);
            solver.add(z3::implies(selectors.back(),formula));
        }
        path.assumptions.push_back(it->second);
    }

    z3::expr define(SmtPath& path, unsigned id, const z3::expr& rhs) {
        auto sym = "ssa_" + std::to_string(id) + "_" + std::to_string(++version);
        auto value = ctx.constant(sym.c_str(),rhs.get_sort());
        append(path,value == rhs);
        return value;
    }

    bool check(SmtPath& path, const z3::expr& formula, unsigned line, Clock::time_point deadline) {
        append(path,formula);
        z3::expr_vector active(ctx);
        for (auto id : path.assumptions) active.push_back(selectors.at(id));
        auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) throw PathLimit("analysis_timeout");
        solver.set("timeout", static_cast<unsigned>(std::min<long long>(timeout_ms,remaining)));
        const bool cached = learn_conflicts && conflicts(path);
        auto previous=(!cached && reuse_models) ? satisfying_model(path) : std::nullopt;
        auto result = cached ? z3::unsat : previous ? z3::sat : profile.measure(profile.path_queries,[&]{return solver.check(active);});
        ++sequence;
        if (!dump_dir.empty()) {
            z3::solver standalone(ctx);
            for (auto id : path.assumptions) standalone.add(formulas.at(id));
            auto file = dump_dir / ("query-" + std::to_string(sequence) + ".smt2");
            std::ofstream out(file);
            if (!out) throw std::runtime_error("cannot write SMT query");
            out << "; source line " << line << ", result " << result << "\n";
            for (const auto& [id,label] : names) out << "; input_" << id << " = " << label << "\n";
            out << standalone.to_smt2();
            if (!out) throw std::runtime_error("incomplete SMT dump");
        }
        if (result == z3::unsat) {
            ++unsat;
            if (cached) ++pruned_by_core;
            else if (learn_conflicts) remember_conflict();
            return false;
        }
        if (result == z3::unknown) {
            last_unknown = solver.reason_unknown();
            if (last_unknown == "timeout" || last_unknown == "canceled") {
                ++timeouts;
                throw PathLimit("solver_timeout");
            }
            ++unknown;
            throw PathLimit("solver_unknown");
        }
        ++sat;
        auto model = previous ? *previous : solver.get_model();
        if (previous) ++reused_sat;
        else if (reuse_models) {
            recent_models.push_front(model);
            if (recent_models.size()>4) recent_models.pop_back();
        }
        for (const auto& [id,p] : parameters) {
            auto value = model.eval(p,true);
            if (p.is_bool()) path.witness[names.at(id)] = value.is_true() ? "true" : "false";
            else {
                auto u = value.get_numeral_uint64();
                auto t = input_types.at(id);
                if (t.is_signed && (u >> (t.bits-1))) {
                    auto magnitude = (~u + 1) & (UINT64_MAX >> (64-t.bits));
                    path.witness[names.at(id)] = "-" + std::to_string(magnitude);
                } else path.witness[names.at(id)] = std::to_string(u);
            }
        }
        return true;
    }

    std::vector<std::string> conditions(const SmtPath& path) const {
        std::vector<std::string> result;
        for (auto id : path.assumptions) result.push_back(formulas.at(id).to_string());
        return result;
    }
};
