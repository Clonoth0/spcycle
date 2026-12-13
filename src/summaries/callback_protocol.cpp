#include "summaries/callback_protocol.hpp"
#include "summaries/container_model.hpp"

namespace callback_protocol {
namespace {
std::string spelling(CXType t) { return str(clang_getTypeSpelling(clang_getCanonicalType(t))); }
std::string qualified(Cursor c) {
    std::string n=name(c);
    for (auto p=clang_getCursorSemanticParent(c); !clang_Cursor_isNull(p) && p.kind!=CXCursor_TranslationUnit;
         p=clang_getCursorSemanticParent(p)) {
        if (!name(p).empty()) n=name(p)+"::"+n;
    }
    return n;
}
}
std::optional<Receiver> receiver(CXType t) {
    auto s=spelling(t);
    if (s=="BT::Signal<>") return Receiver::BlackboardSignal;
    if (s=="boost::signals2::signal<void ()>") return Receiver::BoostSignal;
    if (s=="spdlog::sinks::callback_sink<spdlog::details::null_mutex>") return Receiver::CallbackSink;
    return {};
}
std::optional<Action> action(Cursor expr) {
    auto c=expression_call(expr);
    if (c.kind!=CXCursor_CallExpr) return {};
    auto method=clang_getCursorReferenced(c);
    if (method.kind!=CXCursor_CXXMethod) return {};
    auto scope=qualified(clang_getCursorSemanticParent(method)), op=name(method);
    if (scope=="BT::Signal" && op=="subscribe") return Action::Subscribe;
    if (scope=="BT::Signal" && op=="notify") return Action::Notify;
    if (scope=="boost::signals2::signal" && op=="connect") return Action::Connect;
    if (scope=="boost::signals2::signal" && op=="operator()") return Action::Emit;
    if (scope=="boost::signals2::signal" && op=="disconnect_all_slots") return Action::DisconnectAll;
    if (scope=="boost::signals2::connection" && op=="disconnect") return Action::Disconnect;
    if (scope=="spdlog::sinks::base_sink" && op=="log") return Action::Log;
    if (scope=="spdlog::sinks::base_sink" && op=="flush") return Action::Flush;
    return {};
}
Cursor named_boost_target(Cursor c) {
    auto n=clang_getNullCursor();
    if (action(c)!=Action::Connect || clang_Cursor_getNumArguments(c)!=2 ||
        position(clang_Cursor_getArgument(c,1))!=0) return n;
    auto slot=expression_call(clang_Cursor_getArgument(c,0));
    if (slot.kind!=CXCursor_CallExpr || clang_getCursorReferenced(slot).kind!=CXCursor_Constructor ||
        qualified(clang_getCursorSemanticParent(clang_getCursorReferenced(slot)))!="boost::signals2::slot" ||
        clang_Cursor_getNumArguments(slot)!=1) return n;
    auto target=expression_call(clang_Cursor_getArgument(slot,0));
    return target.kind==CXCursor_DeclRefExpr && pointer_kind(target)=="function"?target:n;
}
Children container_fields(Cursor var) {
    auto type=clang_getCanonicalType(clang_getCursorType(var));
    if (type.kind!=CXType_Record) return {};
    auto d=clang_getCursorDefinition(clang_getTypeDeclaration(type));
    if (d.kind!=CXCursor_StructDecl || !clang_Location_isFromMainFile(clang_getCursorLocation(d))) return {};
    auto init=expression_call(clang_Cursor_getVarDeclInitializer(var));
    if (init.kind!=CXCursor_CallExpr || clang_getCursorReferenced(init).kind!=CXCursor_Constructor ||
        clang_Cursor_getNumArguments(init)!=0) return {};
    Children fields;
    for (auto field:children(d)) {
        if (field.kind==CXCursor_TypeAliasDecl || field.kind==CXCursor_TypedefDecl) continue;
        if (field.kind!=CXCursor_FieldDecl) return {};
        auto t=clang_getCursorType(field);
        if (!function_sequence(t) && container_kind(t)==ContainerKind::Other) return {};
        for (auto part:children(field)) if (clang_isExpression(part.kind)) return {};
        fields.push_back(field);
    }
    return fields;
}

bool connection_copy(Cursor expr) {
    auto c=expression_call(expr);
    if (c.kind!=CXCursor_CallExpr || clang_Cursor_getNumArguments(c)!=1 ||
        spelling(clang_getCursorType(c))!="boost::signals2::connection") return false;
    auto ctor=clang_getCursorReferenced(c);
    return ctor.kind==CXCursor_Constructor && clang_CXXConstructor_isCopyConstructor(ctor) &&
           expression_call(clang_Cursor_getArgument(c,0)).kind==CXCursor_DeclRefExpr;
}

bool function_sequence(CXType type) {
    auto t=clang_getCanonicalType(type);
    auto kind=pointer_kind(t);
    if (kind!="vector" && kind!="deque" && kind!="list") return false;
    auto element=clang_Type_getTemplateArgumentAsType(t,0);
    if (pointer_kind(element)!="function" || clang_Type_getNumTemplateArguments(t)!=2 ||
        pointer_kind(clang_Type_getTemplateArgumentAsType(t,1))!="allocator") return false;
    auto signature=clang_Type_getTemplateArgumentAsType(element,0);
    return signature.kind==CXType_FunctionProto && clang_getNumArgTypes(signature)==0 &&
           !clang_isFunctionTypeVariadic(signature) && clang_getResultType(signature).kind==CXType_Void;
}

bool message_type(CXType t) {
    t=clang_getCanonicalType(t);
    return t.kind==CXType_LValueReference && spelling(clang_getPointeeType(t))=="const spdlog::details::log_msg";
}
bool message_field(Cursor expr) {
    auto field=clang_getCursorReferenced(expr);
    return expr.kind==CXCursor_MemberRefExpr && field.kind==CXCursor_FieldDecl &&
           qualified(clang_getCursorSemanticParent(field))=="spdlog::details::log_msg" &&
           (name(field)=="level" || name(field)=="thread_id");
}

std::optional<Message> message(Cursor c) {
    c=expression_call(c);
    if (c.kind!=CXCursor_CallExpr || spelling(clang_getCursorType(c))!="spdlog::details::log_msg" ||
        clang_getCursorReferenced(c).kind!=CXCursor_Constructor) return {};
    const int argc=clang_Cursor_getNumArguments(c);
    if (!argc) return Message{};
    if (argc!=3) return {};
    // The string_view conversions must not hide calls with side effects.
    for (int i:{0,2}) {
        auto view=expression_call(clang_Cursor_getArgument(c,i));
        if (view.kind!=CXCursor_CallExpr || clang_getCursorReferenced(view).kind!=CXCursor_Constructor ||
            clang_Cursor_getNumArguments(view)!=1 ||
            expression_call(clang_Cursor_getArgument(view,0)).kind!=CXCursor_StringLiteral) return {};
    }
    auto level=expression_call(clang_Cursor_getArgument(c,1));
    auto decl=clang_getCursorReferenced(level);
    if (level.kind!=CXCursor_DeclRefExpr || decl.kind!=CXCursor_EnumConstantDecl ||
        spelling(clang_getCursorType(level))!="spdlog::level::level_enum") return {};
    return Message{clang_getEnumConstantDeclValue(decl),clang_getCursorReferenced(c)};
}

std::optional<bool> Message::uses_thread_id() const {
    if (!explicit_level) return false;
    // In spdlog 1.14 the three-argument overload delegates to the full
    // constructor. Inspect its active member initializers after preprocessing.
    auto definition=clang_getCursorDefinition(constructor);
    if (clang_Cursor_isNull(definition)) return {};
    for (auto child:children(definition)) {
        if (child.kind!=CXCursor_CallExpr || clang_Cursor_getNumArguments(child)!=5 ||
            spelling(clang_getCursorType(child))!="spdlog::details::log_msg") continue;
        auto implementation=clang_getCursorDefinition(clang_getCursorReferenced(child));
        if (clang_Cursor_isNull(implementation)) return {};
        auto fields=children(implementation);
        for (size_t i=0;i<fields.size();++i) {
            if (fields[i].kind!=CXCursor_MemberRef || name(fields[i])!="thread_id") continue;
            if (i+1==fields.size() || fields[i+1].kind!=CXCursor_CallExpr ||
                qualified(clang_getCursorReferenced(fields[i+1]))!="spdlog::details::os::thread_id") return {};
            return true;
        }
        return false;
    }
    return {};
}
}
