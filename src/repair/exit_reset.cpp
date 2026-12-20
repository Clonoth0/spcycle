#include "repair/exit_reset.hpp"
#include "engine/path_state.hpp"
#include "frontend/cfg.hpp"

namespace {
struct Atom {
    std::string owner, field, declaration;
    std::string statement() const { return "if ("+owner+") "+owner+"->"+field+".reset(); "; }
};

void scan(Cursor node,const std::map<std::string,std::string>& locals,std::map<std::string,Atom>& atoms) {
    auto decl=clang_getCursorReferenced(node);
    auto parts=children(node);
    if (node.kind==CXCursor_MemberRefExpr && decl.kind==CXCursor_FieldDecl &&
        pointer_kind(decl)=="shared_ptr" && parts.size()==1) {
        auto arrow=expression_call(parts.front());
        auto op=clang_getCursorReferenced(arrow);
        if (arrow.kind==CXCursor_CallExpr && in_std(op) && name(op)=="operator->" &&
            clang_Cursor_getNumArguments(arrow)==1) {
            auto base=expression_call(clang_Cursor_getArgument(arrow,0));
            auto it=locals.find(field_id(clang_getCursorReferenced(base)));
            if (base.kind==CXCursor_DeclRefExpr && it!=locals.end() && !name(decl).empty()) {
                Atom edit{it->second,name(decl),field_id(decl)};
                atoms.emplace(edit.statement(),edit);
            }
        }
    }
    for (auto child:parts) scan(child,locals,atoms);
}

// The unsaved overlay retains the compilation directory, include search order,
// filename and line numbers used by the original contracts.
struct TrialUnit {
    CXTranslationUnit tu=nullptr;
    ~TrialUnit() { if (tu) clang_disposeTranslationUnit(tu); }
};

std::pair<Cursor,Cursor> find_entry(CXTranslationUnit unit,const std::string& usr) {
    for (auto fn:children(clang_getTranslationUnitCursor(unit))) {
        if (fn.kind!=CXCursor_FunctionDecl || field_id(fn)!=usr) continue;
        for (auto c:children(fn)) if (c.kind==CXCursor_CompoundStmt) return {fn,c};
    }
    throw std::runtime_error("patched entry definition missing");
}

VariantCheck check(Cursor fn,Cursor body,const Limits& opts,Clock::time_point start,unsigned& remaining) {
    VariantCheck result;
    result.origin="exit_reset";
    result.all=opts.include_rooted_cycles.value_or(false);
    result.read_rules(opts.behavior_file,name(fn));
    result.reason=RepairTrace(fn,true,true,opts.summaries.get(),opts.loop_summary).limitation;
    if (!result.reason.empty() || !remaining) {
        if (!remaining) result.reason="max_states";
        return result;
    }
    auto budget=opts;
    budget.max_states=remaining;
    ControlFlow().run(fn,body,budget,0,true,start,&result);
    remaining-=static_cast<unsigned>(result.states);
    return result;
}
}

void synthesize_exit_reset(CXIndex index,Cursor entry,Cursor body,const std::string& file,
                           const std::vector<const char*>& flags,const Limits& limits,Clock::time_point start) {
    using namespace json_output;
    const auto deadline=start+std::chrono::seconds(limits.analysis_timeout_s);
    std::vector<std::string> attempts,edits;
    unsigned remaining=limits.max_states;
    const auto usr=field_id(entry);
    auto finish=[&](std::string status,std::string reason) {
        std::cout<<obj({{"entry",quote(name(entry))},{"repair_grammar",quote("scope_exit_reset")},
            {"status",quote(status)},{"reason",quote(reason)},{"attempts",array(attempts)},{"edits",array(edits)},
            {"explored_states",number(limits.max_states-remaining)}})<<"\n";
    };
    if (clang_getCursorResultType(entry).kind!=CXType_Void)
        return finish("UNVERIFIED","scope-exit grammar currently requires a void entry");
    const auto unit=clang_Cursor_getTranslationUnit(entry);
    CXFile main=clang_getFile(unit,file.c_str()),end_file=nullptr;
    size_t length=0;
    const char* buffer=clang_getFileContents(unit,main,&length);
    unsigned offset=0,line=0;
    clang_getExpansionLocation(clang_getRangeEnd(clang_getCursorExtent(body)),&end_file,&line,nullptr,&offset);
    if (!buffer || end_file!=main || !offset || offset>length || buffer[offset-1]!='}')
        return finish("UNVERIFIED","no editable main-file closing brace");
    --offset;
    std::map<std::string,std::string> locals;
    for (auto stmt:children(body)) if (stmt.kind==CXCursor_DeclStmt)
        for (auto var:children(stmt)) if (var.kind==CXCursor_VarDecl && pointer_kind(var)=="shared_ptr" &&
            clang_getCursorLinkage(var)==CXLinkage_NoLinkage && clang_Cursor_getStorageClass(var)!=CX_SC_Static)
            locals.emplace(field_id(var),name(var));
    std::map<std::string,Atom> found;
    scan(body,locals,found);
    auto base=check(entry,body,limits,start,remaining);
    if (base.status=="VERIFIED_WITHIN_BOUNDS") return finish("NOT_APPLICABLE","original meets the supplied contracts");
    if (base.status!="REJECTED") return finish("UNVERIFIED",base.reason);
    if (found.empty()) return finish("NO_REPAIR_IN_CURRENT_SPACE","no eligible local owner/field at scope exit");

    z3::context ctx;
    z3::optimize optimizer(ctx);
    std::vector<z3::expr> decisions;
    std::vector<Atom> atoms;
    auto count=ctx.int_val(0);
    for (const auto& [key,atom]:found) {
        auto d=ctx.bool_const(("reset_"+std::to_string(atoms.size())).c_str());
        atoms.push_back(atom);
        decisions.push_back(d);
        count=count+z3::ite(d,ctx.int_val(1),ctx.int_val(0));
    }
    optimizer.add(count>0);
    auto objective=optimizer.minimize(count);
    for (unsigned round=1;round<=limits.max_repair_iterations;++round) {
        auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
        if (ms<1 || !remaining) return finish("UNVERIFIED",remaining?"analysis_timeout":"max_states");
        z3::params params(ctx);
        params.set("timeout",static_cast<unsigned>(std::min<long long>(ms,limits.solver_timeout_ms)));
        optimizer.set(params);
        auto result=optimizer.check();
        if (result==z3::unknown) return finish("UNVERIFIED","reset optimizer unknown");
        if (result==z3::unsat) return finish("NO_REPAIR_IN_CURRENT_SPACE","bounded exit insertion space exhausted");
        auto model=optimizer.get_model();
        auto cost=model.eval(count,true).simplify();
        if (!z3::eq(cost,optimizer.lower(objective).simplify()) || !z3::eq(cost,optimizer.upper(objective).simplify()))
            return finish("UNVERIFIED","reset cost bounds did not close");
        std::string insertion;
        std::vector<std::string> chosen;
        auto block=ctx.bool_val(false);
        for (size_t i=0;i<atoms.size();++i) {
            bool selected=model.eval(decisions[i],true).is_true();
            block=block || (selected?!decisions[i]:decisions[i]);
            if (selected) {
                insertion+=atoms[i].statement();
                chosen.push_back(obj({{"owner",quote(atoms[i].owner)},{"field",quote(atoms[i].field)},
                                      {"field_id",quote(atoms[i].declaration)}}));
            }
        }
        std::string text(buffer,length);
        text.insert(offset,insertion);
        CXUnsavedFile overlay{file.c_str(),text.c_str(),static_cast<unsigned long>(text.size())};
        TrialUnit trial;
        if (clang_parseTranslationUnit2(index,file.c_str(),flags.data(),static_cast<int>(flags.size()),&overlay,1,
            CXTranslationUnit_None,&trial.tu)!=CXError_Success) return finish("UNVERIFIED","overlay parse failed");
        for (unsigned i=0;i<clang_getNumDiagnostics(trial.tu);++i) {
            auto diagnostic=clang_getDiagnostic(trial.tu,i);
            bool error=clang_getDiagnosticSeverity(diagnostic)>=CXDiagnostic_Error;
            clang_disposeDiagnostic(diagnostic);
            if (error) return finish("UNVERIFIED","rewritten TU has a compilation diagnostic");
        }
        auto [fn,patched_body]=find_entry(trial.tu,usr);
        auto verification=check(fn,patched_body,limits,start,remaining);
        attempts.push_back(obj({{"round",number(round)},{"atoms",array(chosen)},{"verification",verification.json()}}));
        if (verification.status=="VERIFIED_WITHIN_BOUNDS") {
            edits.push_back(obj({{"file",quote(file)},{"line",number(line)},{"byte_offset",number(offset)},
                                 {"old",quote("")},{"new",quote(insertion)},{"before",quote("}")}}));
            return finish(verification.status,"minimum number of insertions in the exit-only grammar");
        }
        if (verification.status!="REJECTED") return finish("UNVERIFIED",verification.reason);
        optimizer.add(block);
    }
    finish("ITERATION_LIMIT","max_repair_iterations");
}
