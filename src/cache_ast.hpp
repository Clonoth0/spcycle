#pragma once

// Read direct statements on a modeled API path. Only statements whose ownership
// transfers have been captured may be removed from the upstream fingerprint.
namespace cache_ast {
using Ranges=std::vector<std::pair<size_t,size_t>>;

inline unsigned offset(CXSourceLocation location) {
    unsigned n;
    clang_getExpansionLocation(location,nullptr,nullptr,nullptr,&n);
    return n;
}
inline unsigned begin(Cursor c) { return offset(clang_getRangeStart(clang_getCursorExtent(c))); }
inline unsigned end(Cursor c) { return offset(clang_getRangeEnd(clang_getCursorExtent(c))); }

inline Cursor unwrap(Cursor c) {
    while (!clang_Cursor_isNull(c)) {
        if (c.kind==CXCursor_CallExpr) {
            auto ctor=clang_getCursorReferenced(c);
            if (ctor.kind!=CXCursor_Constructor || !in_std(ctor) || clang_Cursor_getNumArguments(c)!=1) break;
            c=clang_Cursor_getArgument(c,0);
        } else if (c.kind==CXCursor_UnexposedExpr || c.kind==CXCursor_ParenExpr) {
            auto parts=children(c);
            if (parts.size()!=1) break;
            c=parts.front();
        } else break;
    }
    return c;
}
inline bool refers(Cursor expr,Cursor variable) {
    expr=unwrap(expr);
    return expr.kind==CXCursor_DeclRefExpr && clang_equalCursors(clang_getCursorReferenced(expr),variable);
}
inline int slot(Cursor expr,Cursor variable,bool array) {
    expr=unwrap(expr);
    if (!array) return refers(expr,variable)?0:-1;
    if (expr.kind!=CXCursor_ArraySubscriptExpr) return -1;
    auto parts=children(expr);
    if (parts.size()!=2 || !refers(parts[0],variable)) return -1;
    auto index=unwrap(parts[1]);
    if (index.kind!=CXCursor_IntegerLiteral) return -1;
    auto value=clang_Cursor_Evaluate(index);
    if (!value) return -1;
    auto i=clang_EvalResult_getAsLongLong(value);
    clang_EvalResult_dispose(value);
    return i==0 || i==1 ? static_cast<int>(i):-1;
}
inline std::pair<size_t,size_t> statement_line(const std::string& source,Cursor c) {
    auto at=begin(c), limit=end(c);
    if (limit>source.size() || at>=limit) throw std::runtime_error("invalid cache statement extent");
    auto start=source.rfind('\n',at);
    start=start==std::string::npos?0:start+1;
    auto finish=source.find('\n',limit);
    if (finish==std::string::npos || source.find_first_not_of(" \t",start)!=at)
        throw std::runtime_error("unreviewed statement alongside cache transfer");
    auto suffix=source.substr(limit,finish-limit);
    if (!std::regex_match(suffix,std::regex(R"(\s*;?\s*)")))
        throw std::runtime_error("unreviewed expression after cache transfer");
    return {start,finish+1-start};
}

// This pure predicate is evaluated with the concrete key passed on each caller CFG path.
inline CacheKeyTest key_test(Cursor expr,Cursor parameter) {
    auto location=clang_getCursorLocation(expr);
    expr=unwrap(expr);
    bool negate=clang_getCursorUnaryOperatorKind(expr)==CXUnaryOperator_LNot;
    if (negate) expr=unwrap(children(expr).at(0));
    auto fn=clang_getCursorReferenced(expr);
    if (expr.kind==CXCursor_CallExpr && in_std(fn)) {
        if (name(fn)=="empty" && clang_Cursor_getNumArguments(expr)==0) {
            auto call=children(expr);
            if (call.size()==1 && call.front().kind==CXCursor_MemberRefExpr) {
                auto receiver=children(call.front());
                if (receiver.size()==1 && refers(receiver.front(),parameter)) return {"",!negate,location};
            }
        }
        if ((name(fn)=="operator==" || name(fn)=="operator!=") && clang_Cursor_getNumArguments(expr)==2) {
            auto a=clang_Cursor_getArgument(expr,0), b=clang_Cursor_getArgument(expr,1);
            if (!refers(a,parameter)) std::swap(a,b);
            b=unwrap(b);
            auto literal=name(b);
            if (refers(a,parameter) && b.kind==CXCursor_StringLiteral &&
                std::regex_match(literal,std::regex(R"lit("[a-zA-Z0-9_. -]*")lit")))
                return {literal.substr(1,literal.size()-2),(name(fn)=="operator==")!=negate,location};
        }
    }
    throw std::runtime_error("unsupported conditional cache predicate on line "+std::to_string(position(expr,true)));
}

inline std::optional<CacheTransfer> assignment(Cursor stmt,Cursor variable,bool array,Cursor input,
                                                std::optional<CacheKeyTest> guard) {
    stmt=unwrap(stmt);
    if (stmt.kind!=CXCursor_CallExpr) return std::nullopt;
    auto callee=clang_getCursorReferenced(stmt);
    if (!in_std(callee)) return std::nullopt;
    int dst=-1, from=-2;
    if (name(callee)=="operator=" && clang_Cursor_getNumArguments(stmt)==2) {
        dst=slot(clang_Cursor_getArgument(stmt,0),variable,array);
        if (dst<0) return std::nullopt;
        auto rhs=clang_Cursor_getArgument(stmt,1);
        from=slot(rhs,variable,array);
        if (from<0 && !refers(rhs,input)) throw std::runtime_error("unresolved cache assignment source");
    } else if (name(callee)=="reset" && clang_Cursor_getNumArguments(stmt)==0) {
        auto parts=children(stmt);
        if (parts.size()!=1 || parts[0].kind!=CXCursor_MemberRefExpr) return std::nullopt;
        auto base=children(parts[0]);
        if (base.size()!=1) return std::nullopt;
        dst=slot(base[0],variable,array);
        if (dst<0) return std::nullopt;
    } else return std::nullopt;
    if (clang_Cursor_isNull(input)) throw std::runtime_error("cache write outside the modeled value's lifetime");
    return CacheTransfer{static_cast<unsigned>(dst),from,clang_getCursorLocation(stmt),guard};
}

inline void block(Cursor body,CacheSite site,Cursor input,Cursor key,CXFile file,std::string& source,
                  CacheEffects& effects,CacheModel* model,Ranges& removed) {
    Cursor variable=clang_getNullCursor(), forwarded=clang_getNullCursor(), init=clang_getNullCursor();
    Cursor alias_stmt=clang_getNullCursor(), ret=clang_getNullCursor();
    CacheEffect effect{};
    Ranges edits;
    std::map<unsigned,Cursor> local_predicates;
    std::set<unsigned> folded_predicates;
    bool array=false;
    auto stmts=children(body);
    for (auto stmt:stmts) {
        if (stmt.kind==CXCursor_DeclStmt) {
            auto vars=children(stmt);
            if (vars.size()!=1 || vars[0].kind!=CXCursor_VarDecl) continue;
            auto v=vars.front();
            auto initializer=unwrap(clang_Cursor_getVarDeclInitializer(v));
            if (site==CacheSite::MutableLookup && initializer.kind==CXCursor_CallExpr &&
                name(clang_getCursorReferenced(initializer))=="getEntry" &&
                clang_CXXMethod_isConst(clang_getCursorReferenced(initializer))) {
                input=forwarded=v;
                init=initializer;
                alias_stmt=stmt;
                continue;
            }
            if (site==CacheSite::BoardCreate && initializer.kind==CXCursor_CallExpr &&
                name(clang_getCursorReferenced(initializer))=="make_shared") {
                input=v;
                continue;
            }
            auto local_type=clang_getCanonicalType(clang_getCursorType(v));
            if (local_type.kind==CXType_Bool && clang_isConstQualifiedType(local_type) &&
                clang_Cursor_getStorageClass(v)!=CX_SC_Static) local_predicates.emplace(position(v),stmt);
            if (clang_Cursor_getStorageClass(v)!=CX_SC_Static) continue;
            auto t=clang_getCanonicalType(clang_getCursorType(v));
            bool is_array=t.kind==CXType_ConstantArray && clang_getArraySize(t)==2;
            // The legacy single-slot sink/creation summaries handle their original form.
            if (!is_array && effects.count(site)) continue;
            if (is_array) t=clang_getArrayElementType(t);
            auto kind=pointer_kind(t);
            if (kind!="shared_ptr" && kind!="weak_ptr") continue;
            if (!clang_Cursor_isNull(variable)) throw std::runtime_error("multiple cache declarations in one operation");
            auto suffix=source.substr(position(v)+name(v).size(),end(v)-position(v)-name(v).size());
            if (!std::regex_match(suffix,std::regex(is_array?R"(\s*\[\s*2\s*\]\s*)":R"(\s*)")))
                throw std::runtime_error("unsupported cache initializer");
            variable=v;
            array=is_array;
            effect={v,clang_getCursorLocation(v),clang_getCursorTLSKind(v)==CXTLS_None?
                CacheStorage::Static:CacheStorage::ThreadLocal,kind=="shared_ptr"};
            auto prefix=source.substr(begin(v),position(v)-begin(v));
            std::smatch match;
            if (!std::regex_match(prefix,match,std::regex(R"((?:(?:static|thread_local)\s+)+(.+?)\s+)")))
                throw std::runtime_error("unsupported cache type spelling");
            if (model) model->record_type(v,file,begin(v)+match.position(1),match[1].str());
            edits.push_back(statement_line(source,stmt));
            continue;
        }
        if (stmt.kind==CXCursor_ReturnStmt) {
            auto v=children(stmt);
            if (!clang_Cursor_isNull(forwarded) && v.size()==1 && refers(v[0],forwarded)) ret=stmt;
            break;
        }
        if (clang_Cursor_isNull(variable)) continue;
        if (stmt.kind==CXCursor_IfStmt && !clang_Cursor_isNull(key)) {
            auto arms=children(stmt);
            if (arms.size()!=2 && arms.size()!=3) throw std::runtime_error("unsupported cache conditional");
            auto condition=unwrap(arms[0]);
            bool inverted=clang_getCursorUnaryOperatorKind(condition)==CXUnaryOperator_LNot;
            auto ref=inverted?unwrap(children(condition).at(0)):condition;
            auto var=clang_getCursorReferenced(ref);
            auto local=local_predicates.find(position(var));
            bool folded=ref.kind==CXCursor_DeclRefExpr && local!=local_predicates.end() &&
                        clang_equalCursors(var,children(local->second).front());
            auto guard=key_test(folded?clang_Cursor_getVarDeclInitializer(var):condition,key);
            if (folded) {
                if (inverted) guard.equal=!guard.equal;
                guard.location=clang_getCursorLocation(arms[0]);
                if (folded_predicates.insert(position(var)).second) edits.push_back(statement_line(source,local->second));
            }
            for (size_t i=1;i<arms.size();++i) {
                auto arm=arms[i];
                if (i==2) guard.equal=!guard.equal;
                for (auto write:arm.kind==CXCursor_CompoundStmt?children(arm):Children{arm}) {
                    auto op=assignment(write,variable,array,input,guard);
                    if (!op) throw std::runtime_error("unmodeled statement in conditional cache write");
                    effect.transfers.push_back(*op);
                }
            }
            edits.push_back(statement_line(source,stmt));
            continue;
        }
        if (stmt.kind!=CXCursor_CallExpr) continue;
        auto op=assignment(stmt,variable,array,input,{});
        if (!op) continue;
        effect.transfers.push_back(*op);
        edits.push_back(statement_line(source,stmt));
    }
    if (effect.transfers.empty()) return;
    if (!clang_Cursor_isNull(forwarded)) {
        if (clang_Cursor_isNull(ret) || !clang_equalCursors(ret,stmts.back()))
            throw std::runtime_error("unreviewed forwarding result");
        // Compare the residual implementation against the original return expression.
        // Keep original offsets until all AST-based ranges have been collected.
        auto text=source.substr(begin(init),end(init)-begin(init));
        auto span=statement_line(source,alias_stmt);
        auto replacement="return "+text+";";
        auto start=begin(alias_stmt);
        if (start+replacement.size()>span.first+span.second-1) throw std::runtime_error("unsupported forwarding extent");
        source.replace(start,replacement.size(),replacement);
        edits.emplace_back(start+replacement.size(),span.first+span.second-1-start-replacement.size());
        edits.push_back(statement_line(source,ret));
    }
    if (!effects.emplace(site,effect).second) throw std::runtime_error("overlapping persistent cache effects");
    removed.insert(removed.end(),edits.begin(),edits.end());
}

inline void inspect(Cursor method,CXFile file,std::string& source,CacheEffects& effects,CacheModel* model,
                    Ranges& removed,bool board) {
    const auto label=name(method);
    const auto owner=name(clang_getCursorSemanticParent(method));
    if (board ? owner!="Blackboard" : owner!="async_logger") return;
    for (auto body:children(method)) if (body.kind==CXCursor_CompoundStmt) {
        if (board) {
            if (label=="getEntry" && !clang_CXXMethod_isConst(method))
                block(body,CacheSite::MutableLookup,clang_getNullCursor(),clang_Cursor_getArgument(method,0),file,source,effects,model,removed);
            if (label=="createEntryImpl")
                block(body,CacheSite::BoardCreate,clang_getNullCursor(),clang_Cursor_getArgument(method,0),file,source,effects,model,removed);
        } else if (label=="backend_sink_it_" || label=="backend_flush_") {
            for (auto loop:children(body)) if (loop.kind==CXCursor_CXXForRangeStmt) {
                Cursor element=clang_getNullCursor();
                for (auto part:children(loop)) {
                    if (part.kind==CXCursor_VarDecl) element=part;
                    if (part.kind==CXCursor_CompoundStmt && !clang_Cursor_isNull(element))
                        block(part,label=="backend_flush_"?CacheSite::BackendFlush:CacheSite::Sink,
                              element,clang_getNullCursor(),file,source,effects,model,removed);
                }
            }
        }
    }
}
} // namespace cache_ast

inline void read_cache_transfers(CXTranslationUnit tu,CXFile file,std::string& source,CacheEffects& effects,
                                 CacheModel* model,cache_ast::Ranges& edits,bool board) {
    auto visit=[&](auto& self,Cursor parent)->void {
        for (auto c:children(parent)) {
            CXFile origin=nullptr;
            clang_getExpansionLocation(clang_getCursorLocation(c),&origin,nullptr,nullptr,nullptr);
            if (!origin || !clang_File_isEqual(origin,file)) continue;
            if (c.kind==CXCursor_Namespace || c.kind==CXCursor_LinkageSpec) self(self,c);
            if (c.kind==CXCursor_CXXMethod && clang_isCursorDefinition(c))
                cache_ast::inspect(c,file,source,effects,model,edits,board);
        }
    };
    visit(visit,clang_getTranslationUnitCursor(tu));
}
