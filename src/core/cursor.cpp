#include "core/cursor.hpp"
#include <stdexcept>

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

thread_local DeclarationSlots* DeclarationSlots::current=nullptr;
DeclarationSlots::DeclarationSlots() : previous(current) { current=this; }
DeclarationSlots::~DeclarationSlots() { current=previous; }

// Keep normal file offsets stable. Extra declaration slots grow upwards
// above Clang's file offsets, separately from container cells growing down.
static constexpr unsigned extra_base=0x80000000u;
unsigned slot_id(Cursor decl) {
    auto offset=position(decl);
    auto* slots=DeclarationSlots::current;
    if (!slots || (decl.kind!=CXCursor_VarDecl && decl.kind!=CXCursor_ParmDecl)) return offset;
    auto& entries=slots->by_offset[offset];
    for (const auto& entry:entries)
        if (clang_equalCursors(entry.declaration,decl)) return entry.slot;
    unsigned id=offset;
    if (!entries.empty()) {
        if (slots->extra_offsets.size()>=0x40000000u)
            throw std::runtime_error("declaration slot limit exceeded");
        id=extra_base+static_cast<unsigned>(slots->extra_offsets.size());
        slots->extra_offsets.push_back(offset);
    }
    entries.push_back({decl,id});
    return id;
}

unsigned slot_offset(unsigned id) {
    auto* slots=DeclarationSlots::current;
    if (slots && id>=extra_base && id-extra_base<slots->extra_offsets.size())
        return slots->extra_offsets[id-extra_base];
    return id;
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
