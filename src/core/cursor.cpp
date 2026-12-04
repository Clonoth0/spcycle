#include "core/cursor.hpp"

std::string str(CXString value) {
    const char* data = clang_getCString(value);
    std::string result = data ? data : "";
    clang_disposeString(value);
    return result;
}
std::string name(Cursor c) { return str(clang_getCursorSpelling(c)); }
Children children(Cursor c) {
    Children result;
    clang_visitChildren(c, [](Cursor child, Cursor, CXClientData data) {
        static_cast<Children*>(data)->push_back(child);
        return CXChildVisit_Continue;
    }, &result);
    return result;
}
unsigned position(Cursor c, bool line) {
    unsigned row, offset;
    clang_getExpansionLocation(clang_getCursorLocation(c), nullptr, &row, nullptr, &offset);
    return line ? row : offset;
}
bool in_std(Cursor decl) {
    for (auto p = clang_getCursorSemanticParent(decl); !clang_Cursor_isNull(p);
         p = clang_getCursorSemanticParent(p)) {
        if (p.kind == CXCursor_Namespace && name(p) == "std") return true;
    }
    return false;
}
std::string pointer_kind(CXType type) {
    auto decl = clang_getTypeDeclaration(clang_getCanonicalType(type));
    auto tmpl = clang_getSpecializedCursorTemplate(decl);
    if (!clang_Cursor_isNull(tmpl)) decl = tmpl;
    return in_std(decl) ? name(decl) : "";
}

std::string pointer_kind(Cursor c) { return pointer_kind(clang_getCursorType(c)); }
std::string field_id(Cursor c) { return str(clang_getCursorUSR(c)); }
unsigned end_line(Cursor c) {
    unsigned line;
    clang_getExpansionLocation(clang_getRangeEnd(clang_getCursorExtent(c)),
                               nullptr, &line, nullptr, nullptr);
    return line;
}

Cursor expression_call(Cursor c) {
    while (c.kind==CXCursor_UnexposedExpr || c.kind==CXCursor_ParenExpr) {
        auto parts=children(c);
        if (parts.size()!=1) break;
        c=parts.front();
    }
    return c;
}
