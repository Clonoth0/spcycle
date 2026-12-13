#pragma once
#include "summaries/callback_protocol.hpp"

// Synchronous Boost.Signals2 signal<void()> with default combiner, ordinary
// connections and bounded aggregate callback bodies. Resolve types/calls through USRs.
namespace signals2_model {
inline std::string record(CXType t) {
    return qualified_decl(clang_getTypeDeclaration(clang_getCanonicalType(t)));
}
inline bool method(Cursor c,const char* owner,const char* op) {
    if (c.kind!=CXCursor_CallExpr || name(c)!=op) return false;
    return qualified_decl(clang_getCursorSemanticParent(clang_getCursorReferenced(c)))==
           std::string("boost::signals2::")+owner;
}
inline std::string tokens(Cursor c) {
    auto tu=clang_Cursor_getTranslationUnit(c);
    CXToken* data=nullptr;
    unsigned n=0;
    clang_tokenize(tu,clang_getCursorExtent(c),&data,&n);
    std::string result;
    for (unsigned i=0;i<n;++i) if (clang_getTokenKind(data[i])!=CXToken_Comment)
        result+=str(clang_getTokenSpelling(tu,data[i]));
    clang_disposeTokens(tu,data,n);
    return result;
}
template<class F> void walk(Cursor c,const F& visit) {
    visit(c);
    for (auto part:children(c)) walk(part,visit);
}
inline Cursor body(Cursor fn) {
    for (auto c:children(clang_getCursorDefinition(fn))) if (c.kind==CXCursor_CompoundStmt) return c;
    throw std::runtime_error("missing callback body");
}
struct Slot {
    Cursor capture=clang_getNullCursor(),actual=clang_getNullCursor(),counter=clang_getNullCursor();
    Cursor handle=clang_getNullCursor(),guard=clang_getNullCursor(),signal=clang_getNullCursor();
    Cursor disconnect=clang_getNullCursor(),nested=clang_getNullCursor();
    Cursor reenter=clang_getNullCursor();
    bool when_connected=false;
    std::optional<unsigned long long> slot_count;
    bool guarded=false;
};
struct Model : CacheModel {
    Model():CacheModel("boost_signals2") {}
    std::map<unsigned,Slot> slots;
    std::set<unsigned> deadlines;
    std::map<unsigned,Cursor> input_bools;
    bool snapshots=false,recursive=false;

    void connect(Cursor call,bool inside=false) {
        if(slots.count(position(call))) return;
        auto binding=children(call);
        auto receiver=binding.empty()?Children{}:children(binding.front());
        auto type=receiver.size()==1?clang_getCanonicalType(clang_getCursorType(receiver.front())):CXType{};
        if(inside && type.kind==CXType_Pointer) type=clang_getPointeeType(type);
        if(str(clang_getTypeSpelling(type))!="boost::signals2::signal<void ()>")
            throw std::runtime_error("unsupported signal signature or policy");
        auto wrapper=expression_call(clang_Cursor_getArgument(call,0));
        if(!method(wrapper,"slot","slot") || clang_Cursor_getNumArguments(wrapper)!=1)
            throw std::runtime_error("unsupported signal slot conversion");
        auto init=expression_call(clang_Cursor_getArgument(wrapper,0));
        if(init.kind==CXCursor_CXXFunctionalCastExpr) {
            auto parts=children(init);
            if(parts.size()==2 && parts.front().kind==CXCursor_TypeRef) init=expression_call(parts.back());
        }
        if(init.kind!=CXCursor_InitListExpr || clang_Cursor_getNumArguments(call)!=2 ||
           position(clang_Cursor_getArgument(call,1))!=0)
            throw std::runtime_error("unsupported signal slot initializer or connection position");
        auto klass=clang_getTypeDeclaration(clang_getCanonicalType(clang_getCursorType(init)));
        auto args=children(init);
        Children fields;
        Cursor fun=clang_getNullCursor();
        for(auto item:children(klass)) {
            if(item.kind==CXCursor_FieldDecl) fields.push_back(item);
            else if(item.kind==CXCursor_CXXMethod && name(item)=="operator()" && clang_Cursor_isNull(fun)) fun=item;
            else throw std::runtime_error("unsupported signal callable layout");
        }
        if(fields.size()!=args.size() || clang_Cursor_isNull(fun)) throw std::runtime_error("incomplete signal capture");
        Slot shape;
        std::string handle,condition,signal;
        auto field=clang_getNullCursor();
        for(size_t i=0;i<fields.size();++i) {
            auto f=fields[i],arg=expression_call(args[i]);
            auto ft=clang_getCanonicalType(clang_getCursorType(f));
            if(pointer_kind(f)=="shared_ptr" || pointer_kind(f)=="weak_ptr") {
                if(!clang_Cursor_isNull(field)) throw std::runtime_error("multiple captured targets");
                shape.capture=field=f; shape.actual=args[i];
            } else if(ft.kind==CXType_Bool && condition.empty()) {
                condition=name(f); shape.guard=arg;
            } else {
                if(ft.kind!=CXType_Pointer || clang_getCursorUnaryOperatorKind(arg)!=CXUnaryOperator_AddrOf)
                    throw std::runtime_error("unsupported captured address");
                auto referent=expression_call(children(arg).at(0));
                if(referent.kind!=CXCursor_DeclRefExpr) throw std::runtime_error("expected a local captured address");
                auto pointee=record(clang_getPointeeType(ft));
                if(pointee=="boost::signals2::connection" && handle.empty()) {handle=name(f); shape.handle=referent;}
                else if(pointee=="boost::signals2::signal" && signal.empty()) {signal=name(f); shape.signal=referent;}
                else throw std::runtime_error("unsupported signal capture field");
            }
        }
        bool weak=pointer_kind(field)=="weak_ptr";
        auto code=body(fun);
        Cursor local=clang_getNullCursor(), action=clang_getNullCursor(), read=clang_getNullCursor();
        Cursor connected=clang_getNullCursor(),count=clang_getNullCursor();
        walk(code,[&](Cursor c){
            if(c.kind==CXCursor_VarDecl) local=c;
            if(c.kind==CXCursor_MemberRefExpr && clang_equalCursors(clang_getCursorReferenced(c),field)) read=c;
            if(method(c,"connection","disconnect")) shape.disconnect=c;
            else if(method(c,"signal","connect")) shape.nested=c;
            else if(method(c,"signal","operator()")) shape.reenter=c;
            else if(method(c,"connection","connected")) connected=c;
            else if(method(c,"signal","num_slots")) count=c;
            else if(c.kind==CXCursor_CallExpr && !in_std(clang_getCursorReferenced(c))) action=clang_getCursorReferenced(c);
        });
        auto code_text=tokens(code);
        std::string again;
        if(!clang_Cursor_isNull(shape.reenter)) {
            if(signal.empty()) throw std::runtime_error("unresolved recursive signal receiver");
            again="(*"+signal+")();";
            recursive=true;
            std::string test;
            if(!clang_Cursor_isNull(connected)) {
                shape.when_connected=true;
                test=handle+"->connected()";
            } else if(!clang_Cursor_isNull(count)) {
                auto statements=children(code);
                auto parts=statements.size()==1 ? children(statements.front()) : Children{};
                auto expr=parts.empty()?clang_getNullCursor():expression_call(parts.front());
                auto operands=children(expr);
                if(clang_getCursorBinaryOperatorKind(expr)!=CXBinaryOperator_EQ || operands.size()!=2 ||
                   expression_call(operands[1]).kind!=CXCursor_IntegerLiteral)
                    throw std::runtime_error("unsupported recursive slot-count guard");
                auto number=clang_Cursor_Evaluate(operands[1]);
                if(!number) throw std::runtime_error("unresolved signal slot count");
                shape.slot_count=clang_EvalResult_getAsUnsigned(number);
                clang_EvalResult_dispose(number);
                test=signal+"->num_slots()=="+tokens(operands[1]);
            }
            if(!test.empty()) {
                std::string head="{if("+test+")";
                if(code_text.compare(0,head.size(),head)!=0 || code_text.back()!='}')
                    throw std::runtime_error("unsupported conditional recursive callback");
                code_text=code_text.substr(head.size(),code_text.size()-head.size()-1);
            }
        }
        std::string prefix;
        if(!handle.empty()) {
            if(clang_Cursor_isNull(shape.disconnect)) throw std::runtime_error("unresolved captured connection use");
            prefix=(condition.empty()?"":"if("+condition+")")+handle+"->disconnect();";
        } else if(!condition.empty()) throw std::runtime_error("unsupported captured predicate");
        if(clang_Cursor_isNull(field) && (!prefix.empty() || !again.empty()) && code_text=="{"+prefix+again+"}" && (signal.empty() || !again.empty())) {
            slots.emplace(position(call),shape);
            return;
        }
        bool guarded=!clang_Cursor_isNull(local);
        shape.guarded=guarded;
        auto f=name(field), p=name(local), verb=name(action);
        if(!clang_Cursor_isNull(shape.nested)) {
            if(signal.empty() || inside || !weak || !guarded || !prefix.empty() || clang_Cursor_isNull(shape.nested))
                throw std::runtime_error("unsupported nested connection");
            connect(shape.nested,true);
            auto& inner=slots.at(position(shape.nested));
            auto nested_arg=expression_call(inner.actual);
            if(nested_arg.kind==CXCursor_CallExpr && clang_getCursorReferenced(nested_arg).kind==CXCursor_Constructor &&
               clang_Cursor_getNumArguments(nested_arg)==1) nested_arg=expression_call(clang_Cursor_getArgument(nested_arg,0));
            if(!clang_equalCursors(clang_getCursorReferenced(nested_arg),local) ||
               !clang_Cursor_isNull(inner.handle) || !clang_Cursor_isNull(inner.signal) || !clang_Cursor_isNull(inner.guard) ||
               code_text!="{if(auto"+p+"="+f+".lock())"+signal+"->connect("+name(clang_getCursorSemanticParent(inner.capture))+"{"+p+"});"+again+"}")
                throw std::runtime_error("unsupported nested callback binding");
            slots.emplace(position(call),shape);
            return;
        }
        if(clang_Cursor_isNull(read) || clang_Cursor_isNull(action)) throw std::runtime_error("unresolved slot operation");
        auto expected=guarded?"if(auto"+p+"="+f+(weak?".lock()":"")+")"+p+"->"+verb+"();":f+"->"+verb+"();";
        if(code_text!="{"+prefix+again+expected+"}" || (!signal.empty() && again.empty())) throw std::runtime_error("unsupported conditional or additional callback effects");
        Cursor counter=clang_getNullCursor();
        auto increment=body(action);
        walk(increment,[&](Cursor c){if(c.kind==CXCursor_MemberRefExpr)counter=clang_getCursorReferenced(c);});
        if(tokens(increment)!="{++*"+name(counter)+";}" || clang_getCanonicalType(clang_getPointeeType(clang_getCursorType(counter))).kind!=CXType_Int)
            throw std::runtime_error("unsupported target write effect");
        shape.counter=counter;
        slots.emplace(position(call),shape);
        if(!guarded) protocol_fields.emplace(field_id(field),ProtocolField{field,"must_own",{}});
        if(!weak && guarded) {
            auto tu=clang_Cursor_getTranslationUnit(field);
            CXFile file=nullptr;
            clang_getExpansionLocation(clang_getCursorLocation(field),&file,nullptr,nullptr,nullptr);
            size_t size=0;
            auto bytes=clang_getFileContents(tu,file,&size);
            auto start=cache_ast::begin(field),end=position(field);
            while(end>start && std::isspace(static_cast<unsigned char>(bytes[end-1]))) --end;
            auto old=std::string(bytes+start,end-start);
            record_type(field,file,start,old);
            auto use=position(read);
            protocol_fields.emplace(field_id(field),ProtocolField{field,"weaken_and_lock",
                {{use,f,f+".lock()",str(clang_getFileName(file))}}});
        }
    }
    void inspect(Cursor entry) {
        bool named=false;
        walk(entry,[&](Cursor c){
            if (!method(c,"signal","connect")) return;
            if (!clang_Cursor_isNull(callback_protocol::named_boost_target(c))) named=true;
            else connect(c);
        });
        if (named && !slots.empty()) throw std::runtime_error("mixed aggregate and named Signals2 slots");
        if(slots.empty()) return;
        // In the probe protocol an expiry contributes a decimal digit to the
        // returned observation. A live external owner makes it a liveness
        // sample; only samples after external release impose a deadline.
        walk(entry,[&](Cursor c){
            if(c.kind!=CXCursor_ReturnStmt || children(c).size()!=1) return;
            std::set<unsigned> samples;
            std::function<bool(Cursor)> digit=[&](Cursor term) {
                term=expression_call(term);
                auto parts=children(term);
                auto op=clang_getCursorBinaryOperatorKind(term);
                if(op==CXBinaryOperator_Add && parts.size()==2) return digit(parts[0]) && digit(parts[1]);
                if(op==CXBinaryOperator_Mul && parts.size()==2) {
                    auto scale=tokens(parts[0]);
                    if(scale.size()<2 || scale[0]!='1' || scale.find_first_not_of('0',1)!=std::string::npos) return false;
                    term=expression_call(parts[1]);
                }
                if(term.kind==CXCursor_DeclRefExpr) {
                    term=expression_call(clang_Cursor_getVarDeclInitializer(clang_getCursorReferenced(term)));
                    if(!std_call_expired(term)) return true;
                }
                if(!std_call_expired(term)) return false;
                samples.insert(position(term));
                return true;
            };
            if(digit(children(c).front())) deadlines.insert(samples.begin(),samples.end());
        });
        snapshots=deadlines.size()>1;
        if(snapshots || std::any_of(slots.begin(),slots.end(),[](const auto& item){return !clang_Cursor_isNull(item.second.guard);}))
            walk(entry,[&](Cursor c){
                auto param=clang_getCursorReferenced(c);
                if(c.kind==CXCursor_DeclRefExpr && param.kind==CXCursor_ParmDecl &&
                   clang_getCanonicalType(clang_getCursorType(param)).kind==CXType_Bool &&
                   clang_equalCursors(clang_getCursorSemanticParent(param),entry))
                    input_bools.emplace(position(param),c);
            });
    }
    static bool std_call_expired(Cursor c) {
        return c.kind==CXCursor_CallExpr && name(c)=="expired" && in_std(clang_getCursorReferenced(c));
    }
};
} // namespace signals2_model
