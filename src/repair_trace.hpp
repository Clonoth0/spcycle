#pragma once
#include "frontend/loop_summary.hpp"

// A deliberately sufficient trace-preservation proof for the modeled C++17 subset.
// Editable fields may receive writes, but never supply a base, argument, guard,
// returned value, or other read. Every heap access has an independently owned base.
class RepairTrace {
public:
    std::map<std::string,Cursor> declarations;
    std::set<std::string> used;
    std::string limitation;
    const bool variant;
    const bool callback_edits;
    const LibrarySummaries* library;
    const bool loop_summary;
    explicit RepairTrace(Cursor entry,bool verify=false,bool callbacks=false,const LibrarySummaries* summaries=nullptr,
                         bool loops=false): variant(verify), callback_edits(callbacks),library(summaries),loop_summary(loops) {
        auto unit=clang_getTranslationUnitCursor(clang_Cursor_getTranslationUnit(entry));
        catalogue(unit);
        auto result=clang_getCanonicalType(clang_getCursorResultType(entry));
        if (result.kind==CXType_LValueReference || result.kind==CXType_RValueReference)
            reject(entry,"returned reference lifetime after repair is unproven");
        for (int i=0;i<clang_Cursor_getNumArguments(entry);++i)
            if (!integer_type(clang_Cursor_getArgument(entry,i))) reject(entry,"non-scalar entry argument");
        function(entry);
    }
    static std::string qualified(Cursor d) {
        std::string label=name(d);
        for (auto p=clang_getCursorSemanticParent(d);!clang_Cursor_isNull(p) && p.kind!=CXCursor_TranslationUnit;
             p=clang_getCursorSemanticParent(p))
            if (!name(p).empty()) label=name(p)+"::"+label;
        return label;
    }
private:
    std::set<std::string> functions,records;
    void reject(Cursor c,const std::string& reason) {
        if (limitation.empty()) limitation=reason+" on line "+std::to_string(position(c,true));
    }
    void catalogue(Cursor c) {
        for (auto child:children(c)) {
            if (!clang_Location_isFromMainFile(clang_getCursorLocation(child))) continue;
            if (child.kind==CXCursor_FieldDecl && pointer_kind(child)=="shared_ptr")
                declarations.emplace(field_id(child),child);
            else if (clang_isDeclaration(child.kind) || child.kind==CXCursor_LinkageSpec)
                catalogue(child);
        }
    }
    // Keep the pre-optimization field space even if proof fails halfway through the body.
    void scan(Cursor c) {
        auto d=clang_getCursorReferenced(c);
        if (d.kind==CXCursor_FieldDecl && pointer_kind(d)=="shared_ptr") {
            used.insert(field_id(d));
            declarations.emplace(field_id(d),d);
        }
        for (auto child:children(c)) scan(child);
    }
    void function(Cursor fn) {
        auto def=clang_getCursorDefinition(fn);
        if (clang_Cursor_isNull(def) || !clang_Location_isFromMainFile(clang_getCursorLocation(def))) {
            reject(fn,"unavailable helper"); return;
        }
        if (!functions.insert(field_id(def)).second) return;
        for (auto c:children(def)) if (c.kind==CXCursor_CompoundStmt) { scan(c); statement(c); }
    }
    void payload(Cursor call) {
        auto type=clang_Type_getTemplateArgumentAsType(clang_getCanonicalType(clang_getCursorType(call)),0);
        if (integer_type(type)) return;
        auto d=clang_getCursorDefinition(clang_getTypeDeclaration(clang_getCanonicalType(type)));
        if (clang_Cursor_isNull(d) || (d.kind!=CXCursor_StructDecl && d.kind!=CXCursor_ClassDecl)) {
            reject(call,"unproven allocated type"); return;
        }
        if (!records.insert(field_id(d)).second) return;
        for (auto child:children(d)) {
            if (child.kind==CXCursor_Constructor || child.kind==CXCursor_Destructor || child.kind==CXCursor_CXXBaseSpecifier)
                reject(child,"custom lifetime or base initialization");
            if (child.kind!=CXCursor_FieldDecl) continue;
            if (!integer_type(child) && pointer_kind(child)!="shared_ptr" && pointer_kind(child)!="weak_ptr")
                reject(child,"non-passive member");
            for (auto part:children(child)) if (clang_isExpression(part.kind)) reject(part,"member initializer");
        }
    }
    std::set<unsigned> range_locals;
    bool local(Cursor d) const {
        if (d.kind==CXCursor_VarDecl && range_locals.count(slot_id(d))) return true;
        if (d.kind==CXCursor_ParmDecl) return true;
        return d.kind==CXCursor_VarDecl && clang_getCursorSemanticParent(d).kind==CXCursor_FunctionDecl &&
               clang_Cursor_getStorageClass(d)!=CX_SC_Static && clang_Cursor_getStorageClass(d)!=CX_SC_Extern;
    }
    static bool handle(Cursor c) {
        auto kind=pointer_kind(c);
        return kind=="shared_ptr" || kind=="weak_ptr";
    }
    // The executor validates constructor forwarding. Check the same summary and
    // all actual arguments before admitting re-execution of this allocation.
    void factory(Cursor call,Cursor fn) {
        auto def=clang_getCursorDefinition(fn);
        StaticFactory summary;
        try { summary=summarize_static_factory(def); }
        catch (const std::runtime_error& e) { reject(call,e.what()); return; }
        auto ctor=clang_getCursorReferenced(children(summary.allocation).back());
        auto record=clang_getCursorSemanticParent(ctor);
        bool board=bt_method(call,"Blackboard","create") && clang_equalCursors(record,clang_getCursorSemanticParent(def));
        for (auto member:children(record)) {
            if (member.kind==CXCursor_Destructor && !clang_CXXMethod_isDefaulted(member))
                reject(member,"custom factory product destructor");
            if (member.kind!=CXCursor_FieldDecl || handle(member) || integer_type(member)) continue;
            auto type=clang_getTypeDeclaration(clang_getCanonicalType(clang_getCursorType(member)));
            if (board && in_std(type)) {
                auto field=name(member), kind=name(type);
                if ((field=="mutex_" && kind=="mutex") || (field=="entry_mutex_" && kind=="recursive_mutex") ||
                    ((field=="storage_" || field=="internal_to_external_") && kind=="unordered_map")) continue;
            }
            reject(member,"non-passive factory product member");
        }
        for (int i=0;i<clang_Cursor_getNumArguments(call);++i) {
            auto arg=clang_Cursor_getArgument(call,i);
            if (arg.kind==CXCursor_UnexposedExpr && children(arg).empty()) {
                auto formal=children(clang_Cursor_getArgument(def,i));
                if (formal.empty() || !clang_isExpression(formal.back().kind)) {
                    reject(call,"unavailable factory default argument"); return;
                }
                arg=formal.back();
            }
            expression(arg);
        }
    }
    void method_object(Cursor call,bool arrow) {
        auto parts=children(call);
        if (!parts.empty()) for (auto child:children(parts.front())) if (clang_isExpression(child.kind)) {
            auto base=expression_call(child);
            if (arrow && name(clang_getCursorReferenced(base))=="operator->" &&
                in_std(clang_getCursorReferenced(base)) && clang_Cursor_getNumArguments(base)==1)
                base=clang_Cursor_getArgument(base,0);
            expression(base);
            return;
        }
        reject(call,"unsupported method receiver");
    }
    void expression(Cursor c) {
        c=expression_call(c);
        if (clang_Cursor_isNull(c)) return;
        auto fn=clang_getCursorReferenced(c);
        switch (c.kind) {
        case CXCursor_LambdaExpr:
            if (callback_edits) {
                for (auto child:children(c)) {
                    if (child.kind==CXCursor_CompoundStmt) statement(child);
                    else if (clang_isExpression(child.kind)) expression(child);
                }
                return;
            }
            break;
        case CXCursor_MemberRefExpr:
            if (callback_edits && callback_protocol::function_sequence(clang_getCursorType(c))) {
                for (auto child:children(c)) expression(child);
                return;
            }
            if (callback_edits && callback_protocol::message_field(c)) {
                for (auto child:children(c)) expression(child);
                return;
            }
            if (variant && fn.kind==CXCursor_FieldDecl && handle(fn)) { destination(c); return; }
            break;
        case CXCursor_DeclRefExpr:
            if (!local(fn) && !(callback_edits && fn.kind==CXCursor_EnumConstantDecl)) reject(c,"nonlocal variable read");
            return;
        case CXCursor_IntegerLiteral: case CXCursor_CXXNullPtrLiteralExpr: case CXCursor_CXXBoolLiteralExpr:
            return;
        case CXCursor_BinaryOperator: case CXCursor_UnaryOperator:
            if (!integer_type(c)) { reject(c,"non-scalar operation"); return; }
            for (auto part:children(c)) expression(part);
            return;
        case CXCursor_CallExpr:
            if (callback_edits && callback_protocol::connection_copy(c)) {
                expression(clang_Cursor_getArgument(c,0));
                return;
            }
            if (callback_edits && fn.kind==CXCursor_Constructor &&
                callback_protocol::function_sequence(clang_getCursorType(c))) {
                for (int i=0;i<clang_Cursor_getNumArguments(c);++i) expression(clang_Cursor_getArgument(c,i));
                return;
            }
            if (callback_edits && fn.kind==CXCursor_CXXMethod && in_std(fn) &&
                callback_protocol::function_sequence(clang_getCursorType(clang_getCursorSemanticParent(fn)))) {
                auto op=name(fn);
                if (op=="operator[]") {
                    expression(clang_Cursor_getArgument(c,0));
                    expression(clang_Cursor_getArgument(c,1));
                    return;
                }
                if (op=="front" || op=="back" || op=="at" || op=="clear" || op=="pop_back" ||
                    op=="pop_front" || op=="push_back" || op=="emplace_back" || op=="erase") {
                    method_object(c,false);
                    // The executor validates erase(begin()) against the same instance.
                    if (op!="erase")
                        for (int i=0;i<clang_Cursor_getNumArguments(c);++i) expression(clang_Cursor_getArgument(c,i));
                    return;
                }
            }
            if (auto protocol=callback_protocol::action(c);
                callback_edits && (protocol==callback_protocol::Action::Subscribe || protocol==callback_protocol::Action::Connect)) {
                method_object(c,false);
                auto target=protocol==callback_protocol::Action::Connect ? callback_protocol::named_boost_target(c) : clang_Cursor_getArgument(c,0);
                if (clang_Cursor_isNull(target)) reject(c,"unsupported subscription target");
                else expression(target);
                return;
            }
            if (callback_edits && fn.kind==CXCursor_Constructor && callback_protocol::receiver(clang_getCursorType(c))) {
                for (int i=0;i<clang_Cursor_getNumArguments(c);++i) {
                    auto arg=clang_Cursor_getArgument(c,i);
                    if (position(arg)) expression(arg);
                }
                return;
            }
            if (callback_edits && fn.kind==CXCursor_Constructor &&
                (pointer_kind(c)=="function" || (library && library->receiver(clang_getCursorType(c))))) {
                for (int i=0;i<clang_Cursor_getNumArguments(c);++i) expression(clang_Cursor_getArgument(c,i));
                return;
            }
            if (auto inner=elided_handle_value(c); !clang_Cursor_isNull(inner)) { expression(inner); return; }
            if (variant && fn.kind==CXCursor_CXXMethod && clang_CXXMethod_isStatic(fn) && pointer_kind(c)=="shared_ptr") {
                factory(c,fn); return;
            }
            if (variant && in_std(fn) && (name(fn)=="expired" || name(fn)=="lock") &&
                clang_Cursor_getNumArguments(c)==0) {
                method_object(c,false); return;
            }
            if (variant && in_std(fn) && name(fn)=="operator bool") {
                for (auto member:children(c)) for (auto base:children(member))
                    if (clang_isExpression(base.kind)) { expression(base); return; }
            }
            if (fn.kind==CXCursor_Constructor && handle(c) && clang_Cursor_getNumArguments(c)<=1) {
                for (int i=0;i<clang_Cursor_getNumArguments(c);++i) expression(clang_Cursor_getArgument(c,i));
                return;
            }
            if (variant && in_std(fn) && name(fn)=="make_shared" && clang_Cursor_getNumArguments(c)>0) {
                try { constructor_plan(c); }
                catch (const std::runtime_error& e) { reject(c,e.what()); }
                // construct_owner also checks conversions, evaluation order and member effects on every reached path.
                return;
            }
            if (in_std(fn) && name(fn)=="make_shared" && clang_Cursor_getNumArguments(c)==0) {
                payload(c); return;
            }
            if (fn.kind==CXCursor_FunctionDecl && !in_std(fn)) {
                for (int i=0;i<clang_Cursor_getNumArguments(c);++i) expression(clang_Cursor_getArgument(c,i));
                function(fn); return;
            }
            break;
        default: break;
        }
        reject(c,"ownership read or unsupported expression");
    }
    void destination(Cursor lhs) {
        lhs=expression_call(lhs);
        auto field=clang_getCursorReferenced(lhs);
        if (lhs.kind==CXCursor_DeclRefExpr && local(field)) return;
        auto parts=children(lhs);
        if (lhs.kind==CXCursor_MemberRefExpr && field.kind==CXCursor_FieldDecl && handle(field) && parts.size()==1) {
            auto base=expression_call(parts.front());
            if (base.kind==CXCursor_CallExpr && in_std(clang_getCursorReferenced(base)) &&
                name(base)=="operator->" && clang_Cursor_getNumArguments(base)==1) {
                auto owner=expression_call(clang_Cursor_getArgument(base,0));
                if (owner.kind==CXCursor_DeclRefExpr && local(clang_getCursorReferenced(owner)) &&
                    pointer_kind(owner)=="shared_ptr") return;
            }
        }
        reject(lhs,"write base is not an independent owner");
    }
    static bool callback_receiver(Cursor receiver) {
        if (pointer_kind(receiver)=="function") return true;
        auto decl=clang_getCursorReferenced(expression_call(receiver));
        return decl.kind==CXCursor_VarDecl &&
               expression_call(clang_Cursor_getVarDeclInitializer(decl)).kind==CXCursor_LambdaExpr;
    }
    void statement(Cursor c) {
        c=expression_call(c);
        auto parts=children(c);
        switch (c.kind) {
        case CXCursor_TypeAliasDecl: case CXCursor_TypedefDecl:
            return;
        case CXCursor_CompoundStmt: case CXCursor_DeclStmt:
            for (auto part:parts) statement(part);
            return;
        case CXCursor_VarDecl: {
            auto t=clang_getCanonicalType(clang_getCursorType(c));
            auto init=expression_call(clang_Cursor_getVarDeclInitializer(c));
            if (callback_edits && local(c) && !callback_protocol::container_fields(c).empty()) return;
            bool callable=callback_edits && (init.kind==CXCursor_LambdaExpr || callback_protocol::function_sequence(t) || callback_protocol::receiver(t) ||
                callback_protocol::connection_copy(init) || callback_protocol::action(init)==callback_protocol::Action::Connect || pointer_kind(t)=="function" || (library && library->receiver(t)));
            if (!local(c) || (!handle(c) && !integer_type(t) && !callable)) reject(c,"unproven local lifetime");
            expression(clang_Cursor_getVarDeclInitializer(c));
            return;
        }
        case CXCursor_ForStmt:
            if (!loop_summary || ownership_loop(c).bases.empty()) break;
            statement(parts[0]);
            expression(parts[1]);
            expression(parts[2]);
            statement(parts[3]);
            return;
        case CXCursor_CXXForRangeStmt:
            if (!callback_edits || parts.size()!=3 ||
                !callback_protocol::function_sequence(clang_getCursorType(parts[1]))) {
                reject(c,"unsupported range traversal");
                return;
            }
            expression(parts[1]);
            range_locals.insert(slot_id(parts[0]));
            statement(parts[2]);
            range_locals.erase(slot_id(parts[0]));
            return;
        case CXCursor_IfStmt:
            if (variant && (parts.size()==3 || parts.size()==4) &&
                (parts.front().kind==CXCursor_VarDecl || parts.front().kind==CXCursor_DeclStmt)) {
                statement(parts.front());
                parts.erase(parts.begin());
            }
            if (parts.size()!=2 && parts.size()!=3) { reject(c,"unsupported branch"); return; }
            expression(parts.front());
            for (size_t i=1;i<parts.size();++i) statement(parts[i]);
            return;
        case CXCursor_ReturnStmt:
            for (auto part:parts) expression(part);
            return;
        case CXCursor_NullStmt: return;
        case CXCursor_CallExpr: {
            auto fn=clang_getCursorReferenced(c);
            if (callback_edits) {
                if (name(fn)=="operator=" && in_std(fn) && clang_Cursor_getNumArguments(c)==2 &&
                    pointer_kind(clang_Cursor_getArgument(c,0))=="function") {
                    expression(clang_Cursor_getArgument(c,0));
                    expression(clang_Cursor_getArgument(c,1));
                    return;
                }
                auto op=callback_protocol::action(c);
                if (op==callback_protocol::Action::Emit) { expression(clang_Cursor_getArgument(c,0)); return; }
                if (op==callback_protocol::Action::Notify || op==callback_protocol::Action::Disconnect ||
                    op==callback_protocol::Action::DisconnectAll ||
                    op==callback_protocol::Action::Flush || (op==callback_protocol::Action::Log &&
                        callback_protocol::message(clang_Cursor_getArgument(c,0)))) {
                    method_object(c,false); return;
                }
            }
            if (callback_edits && library && library->lookup(fn)) {
                method_object(c,false);
                for (int i=0;i<clang_Cursor_getNumArguments(c);++i) expression(clang_Cursor_getArgument(c,i));
                return;
            }
            if (callback_edits && name(fn)=="operator()" && clang_Cursor_getNumArguments(c)>=1 &&
                callback_receiver(clang_Cursor_getArgument(c,0))) {
                for (int i=0;i<clang_Cursor_getNumArguments(c);++i) expression(clang_Cursor_getArgument(c,i));
                return;
            }
            if (variant && (bt_method(c,"Blackboard","set") || bt_method(c,"Blackboard","unset"))) {
                bool set=bt_method(c,"Blackboard","set");
                if (clang_Cursor_getNumArguments(c)!=(set?2:1)) { reject(c,"unsupported Blackboard overload"); return; }
                try { board_key(c); } catch (const std::runtime_error& e) { reject(c,e.what()); return; }
                method_object(c,true);
                if (set) expression(clang_Cursor_getArgument(c,1));
                return;
            }
            if (in_std(fn) && name(fn)=="operator=" && clang_Cursor_getNumArguments(c)==2 &&
                handle(clang_Cursor_getArgument(c,0))) {
                destination(clang_Cursor_getArgument(c,0)); expression(clang_Cursor_getArgument(c,1)); return;
            }
            if (in_std(fn) && name(fn)=="reset" && clang_Cursor_getNumArguments(c)==0 && !parts.empty()) {
                for (auto base:children(parts.front())) if (clang_isExpression(base.kind)) { destination(base); return; }
            }
            break;
        }
        default: break;
        }
        expression(c);
    }
};
