#pragma once
#include "summaries/callback_protocol.hpp"

// libclang represents an elidable C++11 handle prvalue copy as an anonymous
// CallExpr. Only accept a single same-type prvalue from a resolved producer.
inline Cursor elided_handle_value(Cursor c) {
    if (c.kind!=CXCursor_CallExpr || !clang_Cursor_isNull(clang_getCursorReferenced(c)) ||
        (pointer_kind(c)!="shared_ptr" && pointer_kind(c)!="weak_ptr") || clang_Cursor_getNumArguments(c)!=1)
        return clang_getNullCursor();
    auto parts=children(c);
    if (parts.size()!=1) return clang_getNullCursor();
    auto inner=parts.front();
    while (inner.kind==CXCursor_UnexposedExpr || inner.kind==CXCursor_ParenExpr) {
        auto nested=children(inner);
        if (nested.size()!=1) return clang_getNullCursor();
        inner=nested.front();
    }
    if (inner.kind!=CXCursor_CallExpr || clang_Cursor_isNull(clang_getCursorReferenced(inner)) ||
        !clang_equalTypes(clang_getUnqualifiedType(clang_getCanonicalType(clang_getCursorType(c))),
                          clang_getUnqualifiedType(clang_getCanonicalType(clang_getCursorType(inner)))))
        return clang_getNullCursor();
    auto fn=clang_getCursorReferenced(inner);
    if (in_std(fn) && (fn.kind==CXCursor_Constructor || name(fn)=="make_shared" || name(fn)=="lock")) return inner;
    return clang_getNullCursor();
}

inline CXType allocated_type(Cursor call) {
    return clang_Type_getTemplateArgumentAsType(clang_getCanonicalType(clang_getCursorType(call)),0);
}
inline std::string qualified_decl(Cursor c) {
    std::string result=name(c);
    for (auto p=clang_getCursorSemanticParent(c);!clang_Cursor_isNull(p) && p.kind!=CXCursor_TranslationUnit;
         p=clang_getCursorSemanticParent(p)) result=name(p)+"::"+result;
    return result;
}
inline Cursor record_for(CXType type) {
    auto record=clang_getTypeDeclaration(clang_getCanonicalType(type));
    auto pattern=clang_getSpecializedCursorTemplate(record);
    return clang_Cursor_isNull(pattern) ? record : pattern;
}
inline CXType value_type(CXType t) {
    t=clang_getCanonicalType(t);
    return t.kind==CXType_LValueReference || t.kind==CXType_RValueReference ? clang_getPointeeType(t) : t;
}
inline Cursor default_argument(Cursor param) {
    auto parts=children(param);
    return !parts.empty() && clang_isExpression(parts.back().kind) ? parts.back() : clang_getNullCursor();
}

// Strip only list wrappers and standard smart-pointer constructors. A call
// returning an empty handle can still have effects and must not be skipped.
inline bool passive_member_initializer(Cursor expr) {
    for (;;) {
        auto init=expression_call(expr);
        auto temporary=elided_handle_value(init);
        if (!clang_Cursor_isNull(temporary)) init=temporary;
        if (init.kind==CXCursor_InitListExpr) {
            auto items=children(init);
            if (items.empty()) return true;
            if (items.size()!=1) return false;
            expr=items.front();
            continue;
        }
        if (init.kind==CXCursor_CallExpr && clang_getCursorReferenced(init).kind==CXCursor_Constructor &&
            (pointer_kind(init)=="shared_ptr" || pointer_kind(init)=="weak_ptr")) {
            int count=clang_Cursor_getNumArguments(init);
            if (!count) return true;
            if (count!=1) return false;
            expr=clang_Cursor_getArgument(init,0);
            continue;
        }
        return init.kind==CXCursor_IntegerLiteral || init.kind==CXCursor_CXXBoolLiteralExpr ||
               init.kind==CXCursor_FloatingLiteral || init.kind==CXCursor_CharacterLiteral ||
               init.kind==CXCursor_CXXNullPtrLiteralExpr;
    }
}

// A bare allocation is sound only when constructing and destroying the entire
// object needs no ownership transfers beyond releasing its modeled fields.
inline void validate_default_allocation(CXType type, std::set<std::string>& checked) {
    type=clang_getCanonicalType(type);
    if ((type.kind>=CXType_Bool && type.kind<=CXType_LongDouble) ||
        type.kind==CXType_Pointer || type.kind==CXType_Enum) return;
    if (type.kind==CXType_ConstantArray)
        return validate_default_allocation(clang_getArrayElementType(type),checked);
    auto kind=pointer_kind(type);
    if (kind=="shared_ptr" || kind=="weak_ptr") return;
    auto record=clang_getCursorDefinition(clang_getTypeDeclaration(type));
    if (clang_Cursor_isNull(record) ||
        (record.kind!=CXCursor_StructDecl && record.kind!=CXCursor_ClassDecl) ||
        !clang_Cursor_isNull(clang_getSpecializedCursorTemplate(record)))
        throw std::runtime_error("unsupported default constructor type");
    auto id=field_id(record);
    if (!id.empty() && checked.count(id)) return;
    for (auto member:children(record)) {
        if (member.kind==CXCursor_CXXBaseSpecifier)
            throw std::runtime_error("unsupported default constructor base class");
        if (member.kind==CXCursor_Destructor && !clang_CXXMethod_isDefaulted(member))
            throw std::runtime_error("unsupported destructor of "+name(record));
        if (member.kind==CXCursor_FunctionTemplate && name(member)==name(record))
            throw std::runtime_error("unsupported constructor template");
        if (member.kind==CXCursor_Constructor && clang_CXXConstructor_isDefaultConstructor(member) &&
            !clang_CXXMethod_isDefaulted(member)) {
            // Even an empty body can have default arguments or a mem-initializer.
            auto parts=children(clang_getCursorDefinition(member));
            if (parts.size()!=1 || parts.front().kind!=CXCursor_CompoundStmt || !children(parts.front()).empty())
                throw std::runtime_error("unsupported default constructor effect in "+name(record));
        }
        if (member.kind!=CXCursor_FieldDecl) continue;
        // An embedded, default-constructed Signals2 signal starts with no
        // connections. The protocol tracks its slots after connect().
        auto field_type=clang_getCursorType(member);
        if (callback_protocol::receiver(field_type)!=callback_protocol::Receiver::BoostSignal)
            validate_default_allocation(field_type,checked);
        for (auto part:children(member))
            if (clang_isExpression(part.kind) && !passive_member_initializer(part))
                throw std::runtime_error("unsupported default member initializer for "+name(member));
    }
    if (!id.empty()) checked.insert(id);
}
inline uint64_t header_fingerprint(CXTranslationUnit tu,CXFile file) {
    size_t size=0;
    const char* data=clang_getFileContents(tu,file,&size);
    uint64_t hash=14695981039346656037ULL;
    if (!data) return 0;
    for (size_t i=0;i<size;++i) {
        if (data[i]=='\r' && i+1<size && data[i+1]=='\n') continue;
        hash=(hash^static_cast<unsigned char>(data[i]))*1099511628211ULL;
    }
    return hash;
}

// The pinned ostream sink constructs a unique formatter and mutex in its base.
inline bool reviewed_stream_base(Cursor record,CXType product) {
    if (qualified_decl(record)!="spdlog::sinks::ostream_sink" ||
        qualified_decl(record_for(clang_Type_getTemplateArgumentAsType(product,0)))!="std::mutex") return false;
    auto tu=clang_Cursor_getTranslationUnit(record);
    CXFile declaration=nullptr;
    clang_getExpansionLocation(clang_getCursorLocation(record),&declaration,nullptr,nullptr,nullptr);
    auto directory=fs::u8path(str(clang_getFileName(declaration))).parent_path();
    struct Header { const char* name; uint64_t hash; };
    for (const Header& header: {Header{"ostream_sink.h",0x1b3826d1c439777ULL},
                                Header{"base_sink.h",0x536cf6176f3d9008ULL},
                                Header{"base_sink-inl.h",0x467bba7ae330727cULL},
                                Header{"sink.h",0x8da1b858fdc6537eULL},
                                Header{"sink-inl.h",0x3c8c98bf5fd333e7ULL}}) {
        auto path=(directory/header.name).u8string();
        auto file=clang_getFile(tu,path.c_str());
        if (!file || header_fingerprint(tu,file)!=header.hash) return false;
    }
    return true;
}

struct ConstructorPlan {
    Cursor ctor;
    struct Init { Cursor field; int parameter; bool move; };
    std::vector<Init> initializers;
};

// Resolve only a unique arity-compatible direct constructor. Ambiguous overloads,
// delegating constructors and executable bodies require a more general C++ frontend.
inline ConstructorPlan constructor_plan(Cursor call) {
    auto record=record_for(allocated_type(call));
    bool sink=reviewed_stream_base(record,allocated_type(call));
    int argc=clang_Cursor_getNumArguments(call);
    auto members=children(record);
    Cursor ctor=clang_getNullCursor();
    std::vector<Cursor> fields;
    for (auto member:members) {
        if (member.kind==CXCursor_CXXBaseSpecifier && !sink)
            throw std::runtime_error("unsupported constructed base class");
        if (member.kind==CXCursor_Destructor && !clang_CXXMethod_isDefaulted(member))
            throw std::runtime_error("unsupported constructed object destructor");
        if (member.kind==CXCursor_FieldDecl) fields.push_back(member);
        if (member.kind==CXCursor_FunctionTemplate) throw std::runtime_error("unsupported constructed member template");
        if (member.kind!=CXCursor_Constructor || clang_CXXConstructor_isCopyConstructor(member) ||
            clang_CXXConstructor_isMoveConstructor(member)) continue;
        int n=clang_Cursor_getNumArguments(member);
        if (argc>n || (argc<n && clang_Cursor_isNull(default_argument(clang_Cursor_getArgument(member,argc))))) continue;
        if (!clang_Cursor_isNull(ctor)) throw std::runtime_error("ambiguous parameterized constructor");
        ctor=member;
    }
    if (clang_Cursor_isNull(ctor)) throw std::runtime_error("unsupported parameterized constructor for "+name(record));
    auto def=clang_getCursorDefinition(ctor);
    if (clang_Cursor_isNull(def)) throw std::runtime_error("missing constructor definition");
    auto init=children(def);
    bool body=false;
    std::map<std::string,ConstructorPlan::Init> by_field;
    for (size_t i=0;i<init.size();++i) {
        auto c=init[i];
        if (c.kind==CXCursor_ParmDecl || clang_isAttribute(c.kind)) continue;
        if (c.kind==CXCursor_CompoundStmt && children(c).empty()) {body=true;continue;}
        if (c.kind!=CXCursor_MemberRef || i+1==init.size()) throw std::runtime_error("unsupported constructor effect");
        auto field=clang_getCursorReferenced(c);
        auto expr=unwrap_owner(init[++i]);
        if (expr.kind==CXCursor_InitListExpr && children(expr).size()==1) expr=unwrap_owner(children(expr).front());
        bool move=expr.kind==CXCursor_CallExpr && in_std(clang_getCursorReferenced(expr)) && name(expr)=="move";
        if (move) expr=clang_Cursor_getArgument(expr,0);
        int parameter=formal_index(def,expr);
        by_field.emplace(field_id(field),ConstructorPlan::Init{field,parameter,move});
    }
    if (!body) throw std::runtime_error("unsupported constructor body");
    ConstructorPlan result{def,{}};
    for (auto f:fields) {
        auto type=clang_getCanonicalType(clang_getCursorType(f));
        if (pointer_kind(f)!="shared_ptr" && pointer_kind(f)!="weak_ptr" && type.kind!=CXType_LValueReference &&
            !(type.kind>=CXType_Bool && type.kind<=CXType_LongDouble)) throw std::runtime_error("unsupported constructor member");
        auto it=by_field.find(field_id(f));
        if (it!=by_field.end()) result.initializers.push_back(it->second);
        else for (auto part:children(f)) if (clang_isExpression(part.kind))
            throw std::runtime_error("unsupported default member initializer");
    }
    return result;
}
