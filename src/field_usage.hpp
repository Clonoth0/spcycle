#pragma once
#include <unordered_map>
#include <unordered_set>

// A translation-unit-wide, flow-insensitive def-use index. A read anywhere in
// the TU can veto a declaration-wide change, even outside the selected entry.
struct UseEvidence {
    std::string kind, reason;
    CXSourceLocation location;
};
struct FieldUsage {
    std::string category;
    std::vector<UseEvidence> evidence;
};

class UseIndex {
    struct Node { Cursor c; int parent, function; bool in_lambda; };
    std::vector<Node> nodes;
    std::map<std::string, std::vector<int>> references, calls;
    std::map<std::string, int> declarations;
    std::map<std::string, std::vector<Cursor>> opaque_receivers;

    // Follow conversions such as shared_ptr<T> -> shared_ptr<void> before
    // inspecting the argument type. An opaque callee can retain the enclosing
    // object without the call expression mentioning its field at all.
    void record_opaque_argument(Cursor expr, Cursor call) {
        auto type=clang_getCanonicalType(clang_getCursorType(expr));
        if (pointer_kind(type)=="shared_ptr")
            type=clang_getCanonicalType(clang_Type_getTemplateArgumentAsType(type,0));
        if (type.kind==CXType_Pointer || type.kind==CXType_LValueReference)
            type=clang_getCanonicalType(clang_getPointeeType(type));
        if (type.kind==CXType_Record)
            opaque_receivers[field_id(clang_getTypeDeclaration(type))].push_back(call);
        for (auto child : children(expr)) record_opaque_argument(child,call);
    }

    void index(Cursor c, int parent, int fn, bool lambda) {
        int id = static_cast<int>(nodes.size());
        if (c.kind == CXCursor_FunctionDecl || c.kind == CXCursor_CXXMethod ||
            c.kind == CXCursor_Constructor || c.kind == CXCursor_FunctionTemplate) fn = id;
        lambda |= c.kind == CXCursor_LambdaExpr;
        nodes.push_back({c,parent,fn,lambda});
        if (clang_isDeclaration(c.kind)) declarations[field_id(c)] = id;
        auto ref = clang_getCursorReferenced(c);
        if (!clang_Cursor_isNull(ref)) {
            if (c.kind == CXCursor_CallExpr) calls[field_id(ref)].push_back(id);
            if (c.kind == CXCursor_MemberRefExpr || c.kind == CXCursor_DeclRefExpr ||
                c.kind == CXCursor_MemberRef) references[field_id(ref)].push_back(id);
        }
        if (c.kind==CXCursor_CallExpr && !in_std(ref) &&
            (ref.kind!=CXCursor_FunctionDecl ||
             !clang_Location_isFromMainFile(clang_getCursorLocation(clang_getCursorDefinition(ref))))) {
            for (int i=0;i<clang_Cursor_getNumArguments(c);++i)
                record_opaque_argument(clang_Cursor_getArgument(c,i),c);
        }
        for (auto child : children(c)) index(child,id,fn,lambda);
    }
    static bool wrapper(Cursor c) {
        return c.kind == CXCursor_ParenExpr || c.kind == CXCursor_UnexposedExpr;
    }
    static bool closed(Cursor c) {
        for (; !clang_Cursor_isNull(c); c=clang_getCursorSemanticParent(c)) {
            if (clang_getCursorLinkage(c)==CXLinkage_Internal ||
                (c.kind==CXCursor_Namespace && name(c).empty())) return true;
        }
        return false;
    }
    static Cursor direct_variable(Cursor expr) {
        while (wrapper(expr)) {
            auto parts=children(expr);
            if (parts.size()!=1) return clang_getNullCursor();
            expr=parts[0];
        }
        return expr.kind==CXCursor_DeclRefExpr ? clang_getCursorReferenced(expr) : clang_getNullCursor();
    }
    static bool local(Cursor var) {
        auto owner=clang_getCursorSemanticParent(var);
        return (var.kind==CXCursor_ParmDecl || (var.kind==CXCursor_VarDecl &&
            clang_Cursor_getStorageClass(var)!=CX_SC_Static)) &&
            (owner.kind==CXCursor_FunctionDecl || owner.kind==CXCursor_CXXMethod ||
             owner.kind==CXCursor_Constructor);
    }
    // Facts are keyed by the exact operator-> call. Other reads of the same
    // declaration still pass through the ordinary escape and ownership checks.
    struct ProtocolUse { Cursor check, outcome; bool delivery; };
    struct CursorHash {
        size_t operator()(Cursor c) const { return clang_hashCursor(c); }
    };
    struct CursorEqual {
        bool operator()(Cursor a, Cursor b) const { return clang_equalCursors(a,b); }
    };
    std::unordered_map<Cursor, ProtocolUse, CursorHash, CursorEqual> protocols;
    std::set<std::string> accepted_slots;
    std::unordered_set<Cursor, CursorHash, CursorEqual> failure_tests;

    static Cursor only_child(Cursor c) {
        auto parts=children(c);
        return parts.size()==1 ? parts.front() : clang_getNullCursor();
    }
    static Cursor unwrap(Cursor c) {
        while (wrapper(c)) c=only_child(c);
        return c;
    }
    static bool std_call(Cursor c, const char* spelling) {
        return c.kind==CXCursor_CallExpr && name(c)==spelling && in_std(clang_getCursorReferenced(c));
    }
    static bool same(Cursor a, Cursor b) {
        return !clang_Cursor_isNull(a) && clang_equalCursors(a,b);
    }
    static Cursor presence_var(Cursor expr) {
        auto call=unwrap(expr);
        if (!std_call(call,"operator bool")) return clang_getNullCursor();
        return direct_variable(only_child(only_child(call)));
    }
    static bool bool_return(Cursor stmt, bool expected) {
        if (stmt.kind==CXCursor_CompoundStmt) stmt=only_child(stmt);
        if (stmt.kind!=CXCursor_ReturnStmt) return false;
        auto value=unwrap(only_child(stmt));
        if (value.kind!=CXCursor_CXXBoolLiteralExpr) return false;
        auto v=clang_Cursor_Evaluate(value);
        if (!v) return false;
        bool result=(clang_EvalResult_getAsInt(v)!=0)==expected;
        clang_EvalResult_dispose(v);
        return result;
    }
    // Local shared owner initialized by copying base->field.
    struct Load { Cursor var, field, base; };
    static std::optional<Load> field_load(Cursor stmt) {
        if (stmt.kind!=CXCursor_DeclStmt) return {};
        auto var=only_child(stmt);
        if (pointer_kind(var)!="shared_ptr" || var.kind!=CXCursor_VarDecl || !local(var)) return {};
        auto init=unwrap(clang_Cursor_getVarDeclInitializer(var));
        if (clang_getCursorReferenced(init).kind!=CXCursor_Constructor ||
            clang_Cursor_getNumArguments(init)!=1) return {};
        auto member=unwrap(clang_Cursor_getArgument(init,0));
        auto arrow=unwrap(only_child(member));
        if (member.kind!=CXCursor_MemberRefExpr || !std_call(arrow,"operator->")) return {};
        return Load{var,clang_getCursorReferenced(member),direct_variable(clang_Cursor_getArgument(arrow,0))};
    }

    // The failure branch must terminate before the target is used. Restrict
    // the normal path to a single understood effect, excluding intervening
    // rebindings, jumps, callback registration and uses of derived references.
    void index_submission(Cursor fn, const Children& body) {
        const auto type=clang_getCanonicalType(clang_getCursorResultType(fn)).kind;
        const bool status=type==CXType_Bool && body.size()==4 && bool_return(body.back(),true);
        const bool action=type==CXType_Void && body.size()==3;
        if ((!status && !action) || body[1].kind!=CXCursor_IfStmt) return;
        auto load=field_load(body[0]);
        auto guard=children(body[1]);
        if (!load || guard.size()!=2) return;
        auto failure=guard[1].kind==CXCursor_CompoundStmt ? only_child(guard[1]) : guard[1];
        if (failure.kind==CXCursor_CXXThrowExpr) {
            if (clang_getCursorExceptionSpecificationType(fn)!=CXCursor_ExceptionSpecificationKind_None ||
                children(failure).empty()) return;
        } else if (!(status && bool_return(failure,false))) return;
        auto condition=unwrap(guard[0]);
        if (clang_getCursorUnaryOperatorKind(condition)!=CXUnaryOperator_LNot ||
            !same(presence_var(only_child(condition)),load->var)) return;

        auto effect=unwrap(body[2]);
        Cursor member=clang_getNullCursor();
        bool enqueue=std_call(effect,"operator=") && clang_Cursor_getNumArguments(effect)==2;
        if (enqueue) {
            member=unwrap(clang_Cursor_getArgument(effect,0));
            auto record=direct_variable(clang_Cursor_getArgument(effect,1));
            if (pointer_kind(member)!="shared_ptr" || record.kind!=CXCursor_ParmDecl) return;
        } else {
            auto op=clang_getCursorUnaryOperatorKind(effect);
            if (op!=CXUnaryOperator_PreInc && op!=CXUnaryOperator_PostInc) return;
            member=unwrap(only_child(effect));
        }
        auto arrow=unwrap(only_child(member));
        if (member.kind!=CXCursor_MemberRefExpr || !std_call(arrow,"operator->") ||
            !same(direct_variable(clang_Cursor_getArgument(arrow,0)),load->var)) return;
        failure_tests.insert(unwrap(only_child(condition)));
        protocols.emplace(arrow,ProtocolUse{body[1],failure,false});
        if (enqueue) accepted_slots.insert(field_id(clang_getCursorReferenced(member)));
    }
    // Consume a record from an acknowledged slot: copy and clear the same
    // owner's slot, then unconditionally update its executor for each record.
    void index_delivery(const Children& body) {
        if (body.size()!=3 || !std_call(body[1],"reset") ||
            clang_Cursor_getNumArguments(body[1])!=0 || body[2].kind!=CXCursor_IfStmt) return;
        auto msg=field_load(body[0]);
        if (!msg || !accepted_slots.count(field_id(msg->field))) return;
        auto reset_slot=unwrap(only_child(only_child(body[1])));
        auto base=unwrap(only_child(reset_slot));
        auto branch=children(body[2]);
        if (!same(clang_getCursorReferenced(reset_slot),msg->field) || !std_call(base,"operator->") ||
            !same(direct_variable(clang_Cursor_getArgument(base,0)),msg->base) ||
            branch.size()!=2 || !same(presence_var(branch[0]),msg->var) ||
            branch[1].kind!=CXCursor_CompoundStmt) return;
        auto steps=children(branch[1]);
        if (steps.size()!=2) return;
        auto executor=field_load(steps[0]);
        auto op=clang_getCursorUnaryOperatorKind(steps[1]);
        if (!executor || !same(executor->base,msg->var) ||
            (op!=CXUnaryOperator_PreInc && op!=CXUnaryOperator_PostInc)) return;
        auto member=unwrap(only_child(steps[1]));
        auto arrow=unwrap(only_child(member));
        if (member.kind==CXCursor_MemberRefExpr && std_call(arrow,"operator->") &&
            same(direct_variable(clang_Cursor_getArgument(arrow,0)),executor->var))
            protocols.emplace(arrow,ProtocolUse{body[1],steps[1],true});
    }
public:
    explicit UseIndex(CXTranslationUnit tu) {
        for (auto c : children(clang_getTranslationUnitCursor(tu)))
            if (clang_Location_isFromMainFile(clang_getCursorLocation(c))) index(c,-1,-1,false);
        std::vector<Children> bodies;
        for (const auto& n : nodes) {
            if (n.function<0 || n.c.kind!=CXCursor_CompoundStmt || n.parent!=n.function) continue;
            bodies.push_back(children(n.c));
            index_submission(nodes[n.function].c,bodies.back());
        }
        for (const auto& body : bodies) index_delivery(body);
    }

    FieldUsage analyze(Cursor field) const {
        FieldUsage result;
        bool must=false, unknown=false, transfer=false, optional=false;
        auto note=[&](Cursor c, std::string kind, std::string reason) {
            result.evidence.push_back({std::move(kind),std::move(reason),clang_getCursorLocation(c)});
        };
        auto block=[&](Cursor c, std::string reason) { unknown=true; note(c,"unknown",reason); };
        if (!closed(clang_getCursorSemanticParent(field)) ||
            !clang_Location_isFromMainFile(clang_getCursorLocation(field)))
            block(field,"field uses may exist outside this translation unit");
        auto leaks=opaque_receivers.find(field_id(clang_getCursorSemanticParent(field)));
        if (leaks!=opaque_receivers.end())
            for (auto call : leaks->second) block(call,"enclosing object passed to an opaque call");

        std::deque<int> work;
        std::set<int> visited;
        auto follow=[&](Cursor decl) {
            auto it=references.find(field_id(decl));
            if (it!=references.end()) work.insert(work.end(),it->second.begin(),it->second.end());
        };
        follow(field);
        auto consumer=[&](int id) {
            Cursor c=nodes[id].c;
            if (nodes[id].function<0) { block(c,"read outside a function"); return; }
            Cursor fn=nodes[nodes[id].function].c;
            bool marked=false;
            for (auto attr : children(fn)) if (attr.kind==CXCursor_AnnotateAttr) {
                if (name(attr)=="spcycle:must_complete") {
                    must=true; marked=true;
                    note(attr,"contract","operation must complete while the target is live");
                } else if (name(attr)=="spcycle:skip_if_expired") {
                    optional=true; marked=true;
                    note(attr,"contract","operation may be skipped when the target expires");
                }
            }
            note(c,"dereference","target used by "+name(fn));
            if (!marked) block(c,"no lifetime contract for this read");
        };

        while (!work.empty()) {
            int id=work.front(); work.pop_front();
            if (!visited.insert(id).second) continue;
            Cursor use=nodes[id].c;
            if (nodes[id].in_lambda) { block(use,"closure may retain the value"); continue; }
            int value=id, p=nodes[id].parent;
            while (p>=0 && wrapper(nodes[p].c)) { value=p; p=nodes[p].parent; }
            if (p<0) { block(use,"unclassified use"); continue; }
            Cursor parent=nodes[p].c;
            if (use.kind==CXCursor_MemberRefExpr &&
                clang_equalCursors(clang_getCursorReferenced(use),field)) {
                auto target=clang_getCursorReferenced(parent);
                bool writing=parent.kind==CXCursor_CallExpr && name(target)=="operator=" &&
                    clang_Cursor_getNumArguments(parent)==2 &&
                    clang_equalCursors(clang_Cursor_getArgument(parent,0),nodes[value].c);
                if (!writing) note(use,"read","value loaded from candidate field");
            }
            if (parent.kind==CXCursor_VarDecl) {
                if (!local(parent)) { transfer=true; note(parent,"escape","stored outside the local frame"); }
                else if (pointer_kind(parent)!="shared_ptr") { block(parent,"reference or unsupported local representation"); continue; }
                else note(parent,"copy","copied into local "+name(parent));
                follow(parent);
                continue;
            }
            if (parent.kind==CXCursor_ReturnStmt) {
                transfer=true; note(parent,"return","caller receives a potentially owning value");
                if (nodes[p].function>=0) {
                    if (!closed(nodes[nodes[p].function].c))
                        block(parent,"ownership returned to potentially unseen callers");
                    auto it=calls.find(field_id(nodes[nodes[p].function].c));
                    if (it!=calls.end()) work.insert(work.end(),it->second.begin(),it->second.end());
                }
                continue;
            }
            if (parent.kind==CXCursor_MemberRefExpr && name(parent)=="reset" &&
                in_std(clang_getCursorReferenced(parent)) && nodes[p].parent>=0) {
                Cursor call=nodes[nodes[p].parent].c;
                if (call.kind==CXCursor_CallExpr && clang_Cursor_getNumArguments(call)==0) {
                    note(call,"write","owner slot reset"); continue;
                }
            }
            if (parent.kind==CXCursor_MemberRefExpr && name(parent)=="operator bool" &&
                in_std(clang_getCursorReferenced(parent)) && nodes[p].parent>=0 &&
                failure_tests.count(nodes[nodes[p].parent].c)) {
                note(use,"read","tests owner presence"); continue;
            }
            if (parent.kind!=CXCursor_CallExpr) { block(use,"unmodeled expression consuming the value"); continue; }
            Cursor callee=clang_getCursorReferenced(parent);
            int argc=clang_Cursor_getNumArguments(parent);
            if (in_std(callee) && name(callee)=="move" && argc==1) {
                note(parent,"transfer","owner forwarded as an rvalue");
                work.push_back(p); continue;
            }
            if (callee.kind==CXCursor_Constructor && pointer_kind(parent)=="shared_ptr" && argc==1) {
                note(parent,"copy","shared owner constructed from this value");
                work.push_back(p); continue;
            }
            if (in_std(callee) && name(callee)=="operator=" && argc==2) {
                Cursor lhs=clang_Cursor_getArgument(parent,0);
                if (clang_equalCursors(lhs,nodes[value].c)) {
                    note(use,"write","owner slot assigned"); continue;
                }
                auto dest=direct_variable(lhs);
                if (local(dest)) { note(parent,"copy","assigned to "+name(dest)); follow(dest); }
                else { transfer=true; note(parent,"escape","stored in another ownership slot");
                    auto target=clang_getCursorReferenced(lhs);
                    if (target.kind==CXCursor_FieldDecl || target.kind==CXCursor_VarDecl) follow(target);
                    else block(lhs,"unresolved storage destination");
                }
                continue;
            }
            if (in_std(callee) && name(callee)=="operator->") {
                // A required operation explicitly declares that an expired
                // target is an error, even if its member call is opaque.
                if (nodes[id].function>=0)
                    for (auto attr : children(nodes[nodes[id].function].c))
                        if (attr.kind==CXCursor_AnnotateAttr && name(attr)=="spcycle:must_complete") {
                            must=true;
                            note(attr,"contract","operation must complete while the target is live");
                            note(use,"dereference","required operation uses target");
                        }
                auto protocol=protocols.find(parent);
                if (protocol!=protocols.end()) {
                    const auto& fact=protocol->second;
                    if (fact.delivery) {
                        must=true;
                        note(fact.check,"dequeue","accepted record removed from its owning slot");
                        note(fact.outcome,"required_delivery","dequeued record unconditionally uses this executor");
                    } else {
                        optional=true;
                        note(fact.check,"presence_guard","same local owner checked before submission");
                        note(fact.outcome,"expired_error",fact.outcome.kind==CXCursor_CXXThrowExpr ? "absent target throws before the operation" : "absent target returns failure before the operation");
                    }
                    continue;
                }
                // Only value-consuming scalar operations discharge the escape
                // check. Returning a member by reference would extend the use.
                int member=nodes[p].parent;
                auto scalar=[](CXType t) {
                    auto k=clang_getCanonicalType(t).kind;
                    return (k>=CXType_Bool && k<=CXType_LongDouble) || k==CXType_Enum;
                };
                if (member>=0 && nodes[member].c.kind==CXCursor_MemberRefExpr &&
                    scalar(clang_getCursorType(nodes[member].c))) {
                    int op=nodes[member].parent;
                    while (op>=0 && wrapper(nodes[op].c)) op=nodes[op].parent;
                    if (op>=0 && nodes[op].c.kind==CXCursor_ReturnStmt && nodes[id].function>=0 &&
                        scalar(clang_getCursorResultType(nodes[nodes[id].function].c))) {
                        consumer(id); continue;
                    }
                    if (op>=0 && nodes[op].parent>=0 && nodes[nodes[op].parent].c.kind==CXCursor_CompoundStmt) {
                        auto operation=nodes[op].c;
                        auto unary=clang_getCursorUnaryOperatorKind(operation);
                        if (unary==CXUnaryOperator_PreInc || unary==CXUnaryOperator_PostInc ||
                            unary==CXUnaryOperator_PreDec || unary==CXUnaryOperator_PostDec ||
                            clang_getCursorBinaryOperatorKind(operation)==CXBinaryOperator_Assign) {
                            consumer(id); continue;
                        }
                    }
                }
                block(use,"target access may derive an escaping pointer or reference"); continue;
            }
            if (in_std(callee) && name(callee)=="operator bool") {
                note(use,"read","tests owner presence"); continue;
            }
            if (in_std(callee) && (name(callee)=="push_back" || name(callee)=="emplace_back")) {
                transfer=true; note(parent,"escape","owner retained in a standard container"); continue;
            }
            Cursor fn=clang_getCursorDefinition(callee);
            if (fn.kind!=CXCursor_FunctionDecl || !declarations.count(field_id(fn))) {
                block(parent,"unknown escape through opaque or indirect call"); continue;
            }
            bool bound=false;
            for (int i=0;i<argc && i<clang_Cursor_getNumArguments(fn);++i) {
                if (!clang_equalCursors(clang_Cursor_getArgument(parent,i),nodes[value].c)) continue;
                auto param=clang_Cursor_getArgument(fn,i);
                auto type=clang_getCanonicalType(clang_getCursorType(param));
                if (type.kind==CXType_LValueReference && clang_isConstQualifiedType(clang_getPointeeType(type)))
                    type=clang_getPointeeType(type);
                if (pointer_kind(type)!="shared_ptr") break;
                note(parent,"argument","tracked through "+name(fn)+" parameter "+name(param));
                follow(param); bound=true;
            }
            if (!bound) block(parent,"unresolved argument binding");
        }
        result.category=must ? "MustOwn" : unknown ? "Unknown" : transfer ? "MayOwn" :
                        optional ? "LikelyBorrow" : "Unknown";
        if (result.category=="Unknown" && !unknown) note(field,"unknown","no verified optional use");
        return result;
    }
};





