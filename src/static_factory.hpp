#pragma once

// A summary is admitted only for a single return of shared_ptr<T>(new T(...)).
// Keep parameter positions across both the factory and the allocated constructor.
struct StaticFactory {
    Cursor allocation;
    struct Binding { Cursor field, initializer; int formal; };
    std::vector<Binding> fields;
};

inline Cursor unwrap_owner(Cursor c) {
    for (;;) {
        auto p=children(c);
        if ((c.kind==CXCursor_ParenExpr || c.kind==CXCursor_UnexposedExpr) && p.size()==1)
            c=p.front();
        else if (c.kind==CXCursor_CXXFunctionalCastExpr && pointer_kind(c)=="shared_ptr" &&
                 !p.empty() && clang_isExpression(p.back().kind))
            c=p.back();
        else if (c.kind==CXCursor_CallExpr && clang_getCursorReferenced(c).kind==CXCursor_Constructor &&
                 (pointer_kind(c)=="shared_ptr" || pointer_kind(c)=="weak_ptr") &&
                 clang_Cursor_getNumArguments(c)==1)
            c=clang_Cursor_getArgument(c,0);
        else return c;
    }
}

inline int formal_index(Cursor fn, Cursor expr) {
    expr=unwrap_owner(expr);
    if (expr.kind==CXCursor_DeclRefExpr)
        for (int i=0;i<clang_Cursor_getNumArguments(fn);++i)
            if (clang_equalCursors(clang_getCursorReferenced(expr),clang_Cursor_getArgument(fn,i))) return i;
    throw std::runtime_error("expected constructor ownership forwarded directly from a parameter");
}

inline StaticFactory summarize_static_factory(Cursor fn) {
    Cursor value=clang_getNullCursor();
    for (auto child : children(fn)) if (child.kind==CXCursor_CompoundStmt) {
        auto body=children(child);
        if (body.size()==1 && body.front().kind==CXCursor_ReturnStmt) {
            auto expr=children(body.front());
            if (expr.size()==1) value=unwrap_owner(expr.front());
        }
    }
    if (value.kind!=CXCursor_CXXNewExpr)
        throw std::runtime_error("expected single shared_ptr(new T(...)) return in static factory "+name(fn));
    auto parts=children(value);
    Cursor construct=parts.empty()?clang_getNullCursor():parts.back();
    auto ctor=clang_getCursorDefinition(clang_getCursorReferenced(construct));
    if (construct.kind!=CXCursor_CallExpr || ctor.kind!=CXCursor_Constructor ||
        std::any_of(parts.begin(),parts.end()-1,[](Cursor c){return clang_isExpression(c.kind);}))
        throw std::runtime_error("unsupported allocation in static factory "+name(fn));
    // Account for evaluation of every constructor argument, even when the
    // constructor does not store it. An unused expression may escape an owner.
    std::vector<int> forwarded;
    for (int i=0;i<clang_Cursor_getNumArguments(construct);++i)
        forwarded.push_back(formal_index(fn,clang_Cursor_getArgument(construct,i)));
    StaticFactory result{value,{}};
    std::set<std::string> initialized;
    auto init=children(ctor);
    bool has_body=false;
    for (size_t i=0;i<init.size();++i) {
        Cursor c=init[i];
        if (c.kind==CXCursor_ParmDecl || clang_isAttribute(c.kind)) continue;
        if (c.kind==CXCursor_CompoundStmt && children(c).empty()) { has_body=true; continue; }
        if (c.kind!=CXCursor_MemberRef || i+1>=init.size())
            throw std::runtime_error("unsupported constructor body or initializer in "+name(fn));
        Cursor field=clang_getCursorReferenced(c);
        auto rhs=init[++i];
        int parameter=formal_index(ctor,rhs);
        if (parameter>=clang_Cursor_getNumArguments(construct))
            throw std::runtime_error("unsupported default constructor binding");
        int formal=forwarded.at(parameter);
        if (pointer_kind(field)!="shared_ptr" && pointer_kind(field)!="weak_ptr")
            throw std::runtime_error("unsupported constructor initializer type");
        result.fields.push_back({field,c,formal});
        initialized.insert(field_id(field));
    }
    if (!has_body) throw std::runtime_error("missing factory constructor definition");
    for (auto member : children(clang_getCursorSemanticParent(ctor))) {
        if (member.kind==CXCursor_CXXBaseSpecifier)
            throw std::runtime_error("base initialization in static factory is unsupported");
        if (member.kind!=CXCursor_FieldDecl || initialized.count(field_id(member))) continue;
        for (auto part : children(member)) if (clang_isExpression(part.kind) &&
            part.kind!=CXCursor_CXXBoolLiteralExpr && part.kind!=CXCursor_IntegerLiteral)
            throw std::runtime_error("unmodeled in-class initializer in "+name(fn));
    }
    return result;
}

