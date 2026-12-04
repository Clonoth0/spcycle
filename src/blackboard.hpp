#pragma once

// Match resolved library declarations, not the spelling of a call expression.
inline bool bt_method(Cursor call, const char* record, const char* method) {
    auto decl=clang_getCursorReferenced(call);
    auto owner=clang_getCursorSemanticParent(decl);
    auto ns=clang_getCursorSemanticParent(owner);
    return call.kind==CXCursor_CallExpr && name(decl)==method && name(owner)==record &&
           ns.kind==CXCursor_Namespace && name(ns)=="BT" &&
           clang_getCursorSemanticParent(ns).kind==CXCursor_TranslationUnit;
}

inline std::string board_key(Cursor call) {
    Cursor c=clang_Cursor_getArgument(call,0);
    // Accept a literal wrapped by the implicit std::string constructor.
    for (;;) {
        c=expression_call(c);
        if (c.kind==CXCursor_StringLiteral) {
            auto s=name(c);
            if (s.size()>=2 && s.front()=='"' && s.back()=='"' &&
                s.find('\\')==std::string::npos) return s.substr(1,s.size()-2);
            break;
        }
        if (c.kind!=CXCursor_CallExpr || clang_getCursorReferenced(c).kind!=CXCursor_Constructor ||
            pointer_kind(c)!="basic_string" || clang_Cursor_getNumArguments(c)<1) break;
        c=clang_Cursor_getArgument(c,0);
    }
    throw std::runtime_error("expected a literal Blackboard key on line "+std::to_string(position(call,true)));
}
