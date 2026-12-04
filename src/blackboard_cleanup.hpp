#pragma once

// A returned expiry observation followed by cleanup through the same observer is
// an explicit lifetime expectation in the program. Match declarations, not names.
struct BlackboardCleanup {
    unsigned reset, observer, snapshot, check_line, unset_line;
    std::string key;
};

inline Cursor single_variable(Cursor expr) {
    if (expr.kind==CXCursor_DeclStmt) {
        auto vars=children(expr);
        if (vars.size()==1) expr=vars.front();
    }
    return expr.kind==CXCursor_VarDecl?expr:clang_getNullCursor();
}

inline Cursor local_reference(Cursor expr) {
    Cursor found=clang_getNullCursor();
    unsigned count=0;
    auto visit=[&](auto& self,Cursor node)->void {
        if (node.kind==CXCursor_DeclRefExpr) {
            auto d=clang_getCursorReferenced(node);
            if (d.kind==CXCursor_VarDecl || d.kind==CXCursor_ParmDecl) { found=d; ++count; }
        }
        for (auto child:children(node)) self(self,child);
    };
    visit(visit,expr);
    return count==1?found:clang_getNullCursor();
}

inline std::optional<BlackboardCleanup> cleanup_expectation(Cursor body) {
    auto parts=children(body);
    if (parts.size()<4) return {};
    auto last=parts.size()-1;
    auto reset=parts[last-3], sample=single_variable(parts[last-2]), guard=parts[last-1];
    auto standard=[](Cursor c,const char* method) {
        return c.kind==CXCursor_CallExpr && name(c)==method && in_std(clang_getCursorReferenced(c));
    };
    if (guard.kind!=CXCursor_IfStmt || parts[last].kind!=CXCursor_ReturnStmt ||
        !standard(reset,"reset") || clang_Cursor_getNumArguments(reset)!=0 || clang_Cursor_isNull(sample)) return {};
    auto snapshot=expression_call(clang_Cursor_getVarDeclInitializer(sample));
    auto ret=children(parts[last]);
    if (!standard(snapshot,"expired") || ret.size()!=1 ||
        !clang_equalCursors(clang_getCursorReferenced(expression_call(ret.front())),sample)) return {};
    auto observer=local_reference(snapshot);
    if (clang_Cursor_isNull(observer) || pointer_kind(observer)!="weak_ptr") return {};
    auto branches=children(guard);
    if (branches.size()!=3) return {};
    auto handle=single_variable(branches[0]);
    if (clang_Cursor_isNull(handle)) return {};
    auto lock=expression_call(clang_Cursor_getVarDeclInitializer(handle));
    auto condition=expression_call(branches[1]);
    if (!standard(lock,"lock") || !clang_equalCursors(local_reference(lock),observer) ||
        !standard(condition,"operator bool") || !clang_equalCursors(local_reference(condition),handle)) return {};
    auto cleanup=branches[2];
    if (cleanup.kind==CXCursor_CompoundStmt) {
        auto stmts=children(cleanup);
        if (stmts.size()!=1) return {};
        cleanup=stmts.front();
    }
    cleanup=expression_call(cleanup);
    if (!bt_method(cleanup,"Blackboard","unset") || !clang_equalCursors(local_reference(cleanup),handle)) return {};
    try {
        return BlackboardCleanup{position(reset),position(observer),position(sample),position(snapshot,true),
                                 position(cleanup,true),board_key(cleanup)};
    } catch (const std::runtime_error&) { return {}; }
}
