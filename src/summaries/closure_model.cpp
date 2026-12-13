#include "engine/path_state.hpp"

// Only automatic receiver and function objects have a modeled storage lifetime.
using ProtocolAction=callback_protocol::Action;
using ProtocolReceiver=callback_protocol::Receiver;
namespace {
unsigned local_id(Cursor expr) {
    auto c=expression_call(expr);
    return c.kind==CXCursor_DeclRefExpr ? position(clang_getCursorReferenced(c)) : 0;
}
unsigned copied_local(Cursor c) {
    c=expression_call(c);
    if (c.kind==CXCursor_CallExpr && clang_CXXConstructor_isCopyConstructor(clang_getCursorReferenced(c)))
        c=expression_call(clang_Cursor_getArgument(c,0));
    return local_id(c);
}

bool function_constructor(Cursor c) {
    return c.kind==CXCursor_CallExpr && clang_getCursorReferenced(c).kind==CXCursor_Constructor &&
           pointer_kind(c)=="function";
}
bool lambda_type(Cursor c) {
    return str(clang_getTypeSpelling(clang_getCanonicalType(clang_getCursorType(c)))).find("(lambda at ")!=std::string::npos;
}
std::runtime_error unsupported(Cursor site,const std::string& reason) {
    return std::runtime_error(reason+" on line "+std::to_string(position(site,true)));
}

// Project only direct, typed field reads. Passing the whole message to another
// operation would let code inspect or retain storage outside this model.
void bind_message_fields(Cursor node,Cursor param,const callback_protocol::Message& msg,
                         SmtSolver* solver,SmtPath& path,ScalarEnv& env) {
    auto parts=children(node);
    if (callback_protocol::message_field(node) && parts.size()==1 &&
        clang_equalCursors(clang_getCursorReferenced(expression_call(parts[0])),param)) {
        if (!solver) throw unsupported(node,"message field requires SMT");
        auto width=integer_type(node);
        if (!width) throw unsupported(node,"unsupported message field width");
        auto field=clang_getCursorReferenced(node);
        long long value=0;
        if (name(field)=="level") {
            if (msg.explicit_level) value=*msg.explicit_level;
            else {
                auto decl=clang_getTypeDeclaration(clang_getCanonicalType(clang_getCursorType(field)));
                auto constants=children(decl);
                auto off=std::find_if(constants.begin(),constants.end(),[](Cursor x){
                    return x.kind==CXCursor_EnumConstantDecl && name(x)=="off";
                });
                if (off==constants.end()) throw unsupported(node,"unknown default message level");
                value=clang_getEnumConstantDeclValue(*off);
            }
        } else {
            auto enabled=msg.uses_thread_id();
            if (!enabled) throw unsupported(node,"unresolved thread id initializer");
            if (*enabled) {
                auto target=clang_getTranslationUnitTargetInfo(clang_Cursor_getTranslationUnit(node));
                if (!target) throw unsupported(node,"unknown thread id target");
                auto triple=str(clang_TargetInfo_getTriple(target));
                clang_TargetInfo_dispose(target);
                if (triple.find("-linux-")==std::string::npos && triple.find("-windows-")==std::string::npos)
                    throw unsupported(node,"unsupported operating system thread id");
                env.insert_or_assign(position(node),solver->current_thread_id(path,width->bits));
                return;
            }
        }
        env.insert_or_assign(position(node),solver->bits(value,width->bits));
        return;
    }
    if (node.kind==CXCursor_DeclRefExpr && clang_equalCursors(clang_getCursorReferenced(node),param))
        throw unsupported(node,"unsupported callback message payload read or escape");
    for (auto child:parts) bind_message_fields(child,param,msg,solver,path,env);
}
}

PathState::Closure PathState::make_closure(Cursor expr) {
    auto c=expression_call(expr);
    if (function_constructor(c)) {
        const auto n=clang_Cursor_getNumArguments(c);
        if (n==0) return {};
        if (n==1) return make_closure(clang_Cursor_getArgument(c,0));
    }
    if (c.kind==CXCursor_CXXNullPtrLiteralExpr) return {};
    if (auto slot=sequence_element(c)) return *slot;
    auto copy=callbacks.find(local_id(c));
    if (copy!=callbacks.end()) return copy->second;
    if (c.kind!=CXCursor_LambdaExpr) throw unsupported(c,"unsupported callable initializer");

    Closure result;
    result.origin=context;
    std::map<std::string,Cursor> captures;
    Children initializers;
    for (auto child:children(c)) {
        if (child.kind==CXCursor_VariableRef) captures.emplace(name(child),clang_getCursorReferenced(child));
        else if (child.kind==CXCursor_CompoundStmt) result.body=child;
        else if (clang_isExpression(child.kind)) initializers.push_back(child);
        else if (child.kind==CXCursor_ParmDecl) {
            if (!clang_Cursor_isNull(result.parameter)) throw unsupported(c,"multiple callback parameters");
            auto t=clang_getCanonicalType(clang_getCursorType(child));
            if (!integer_type(t) && !callback_protocol::message_type(t))
                throw unsupported(child,"unsupported callback parameter type");
            result.parameter=child;
        }
    }
    auto code=signals2_model::tokens(c);
    auto close=code.find(']');
    if (code.empty() || code.front()!='[' || close==std::string::npos ||
        code.substr(close+1,code.find('{',close)-close-1).find("mutable")!=std::string::npos)
        throw unsupported(c,"unsupported lambda capture or mutable target");
    std::istringstream list(code.substr(1,close-1));
    std::string item;
    size_t matched=0;
    while (std::getline(list,item,',')) {
        bool reference=item.front()=='&';
        auto start=reference?1u:0u;
        auto equal=item.find('=');
        auto key=item.substr(start,equal==std::string::npos?equal:equal-start);
        auto it=captures.find(key);
        if (key.empty() || it==captures.end()) throw unsupported(c,"expected explicit named lambda capture");
        auto id=position(it->second);
        ++matched;
        if (equal!=std::string::npos) {
            if (reference || pointer_kind(it->second)!="weak_ptr") throw unsupported(c,"unsupported init capture");
            Cursor init=clang_Cursor_getVarDeclInitializer(it->second);
            if (captures.size()==1 && initializers.size()==1) init=initializers.front();
            if (clang_Cursor_isNull(init)) throw unsupported(c,"ambiguous init capture");
            auto ctor=expression_call(init);
            if (ctor.kind!=CXCursor_CallExpr || clang_getCursorReferenced(ctor).kind!=CXCursor_Constructor ||
                pointer_kind(ctor)!="weak_ptr" || clang_Cursor_getNumArguments(ctor)!=1)
                throw unsupported(c,"expected weak_ptr construction from a local owner");
            auto src=local_id(clang_Cursor_getArgument(ctor,0));
            if (!locals.count(src)) throw unsupported(c,"unknown init-capture owner");
            result.weak.emplace(id,locals.at(src));
        } else if (reference) {
            if ((!locals.count(id) && !scalars.count(id) && !callbacks.count(id) &&
                 !protocol_receivers.count(id) && !callback_sequences.count(id)) || references.count(id) || scalar_aliases.count(id))
                throw unsupported(c,"unsupported borrowed capture");
            result.borrowed[id]=generations[id];
        } else if (locals.count(id)) result.strong.emplace(id,locals.at(id));
        else if (weak_handles.count(id)) result.weak.emplace(id,weak_handles.at(id));
        else if (scalars.count(id)) result.values.emplace(id,scalars.at(id));
        else throw unsupported(c,"unsupported value capture");
    }
    if (matched!=captures.size() || clang_Cursor_isNull(result.body))
        throw unsupported(c,"implicit or unrecognized lambda capture");
    return result;
}

unsigned PathState::subscribe(Cursor call,unsigned bus,ProtocolReceiver expected) {
    auto it=protocol_receivers.find(bus);
    if (it==protocol_receivers.end() || it->second!=expected) throw unsupported(call,"unknown subscription receiver");
    Cursor expr=clang_getNullCursor();
    if (expected==ProtocolReceiver::BoostSignal) expr=callback_protocol::named_boost_target(call);
    else if (clang_Cursor_getNumArguments(call)==1) expr=clang_Cursor_getArgument(call,0);
    if (clang_Cursor_isNull(expr)) throw unsupported(call,"unsupported slot or connection position");
    auto target=make_closure(expr);
    if (!clang_Cursor_isNull(target.parameter)) throw unsupported(call,"expected nullary signal target");
    auto id=++next_subscription;
    callback_registrations.emplace(id,CallbackRegistration{bus,expected,std::move(target)});
    return id;
}

void PathState::drop_subscription_local(unsigned id) {
    if (auto token=subscription_tokens.find(id);token!=subscription_tokens.end()) {
        auto reg=callback_registrations.find(token->second);
        subscription_tokens.erase(token);
        if (reg!=callback_registrations.end() && reg->second.kind==ProtocolReceiver::BlackboardSignal &&
            std::none_of(subscription_tokens.begin(),subscription_tokens.end(),
                [&](const auto& other){return other.second==reg->first;})) callback_registrations.erase(reg);
    }
    if (!protocol_receivers.erase(id)) return;
    for (auto it=callback_registrations.begin();it!=callback_registrations.end();) {
        if (it->second.receiver!=id) { ++it; continue; }
        if (it->second.kind==ProtocolReceiver::BlackboardSignal) {
            // The returned shared handle may outlive the signal's weak subscription list.
            it->second.receiver=0;
            ++it;
        } else it=callback_registrations.erase(it);
    }
}

void PathState::isolate_callback_storage() {
    callback_sequences.clear();
    member_sequences.clear();
    forwarded_cells.clear();
    protocol_receivers.clear();
    callback_registrations.clear();
    subscription_tokens.clear();
    dispatch_after=dispatch_limit=0;
}

bool PathState::callback_declaration(Cursor var) {
    auto init=expression_call(clang_Cursor_getVarDeclInitializer(var));
    auto type=clang_getCanonicalType(clang_getCursorType(var));
    auto fields=callback_protocol::container_fields(var);
    if (!fields.empty()) {
        auto& members=member_sequences[position(var)];
        for (auto field:fields) {
            auto key=next_member--;
            members.emplace(field_id(field),key);
            if (callback_protocol::function_sequence(clang_getCursorType(field))) callback_sequences.try_emplace(key);
            else containers.try_emplace(key);
        }
        return true;
    }
    if (callback_protocol::function_sequence(type)) {
        if (init.kind!=CXCursor_CallExpr || clang_getCursorReferenced(init).kind!=CXCursor_Constructor)
            throw unsupported(var,"unsupported callback sequence initializer");
        int argc=clang_Cursor_getNumArguments(init);
        if (argc==0) callback_sequences.try_emplace(position(var));
        else if (clang_CXXConstructor_isCopyConstructor(clang_getCursorReferenced(init)) &&
                 callback_sequences.count(copied_local(init)))
            callback_sequences.emplace(position(var),callback_sequences.at(copied_local(init)));
        else throw unsupported(var,"unsupported callback sequence constructor");
        return true;
    }
    if (auto kind=callback_protocol::receiver(type)) {
        if (init.kind!=CXCursor_CallExpr || clang_getCursorReferenced(init).kind!=CXCursor_Constructor)
            throw unsupported(var,"unsupported protocol receiver initializer");
        int argc=clang_Cursor_getNumArguments(init);
        if (*kind==ProtocolReceiver::CallbackSink) {
            if (argc!=1) throw unsupported(var,"expected callback sink target");
            auto target=make_closure(clang_Cursor_getArgument(init,0));
            callback_registrations.emplace(++next_subscription,CallbackRegistration{position(var),*kind,std::move(target)});
        } else {
            // Boost supplies default policy arguments; reject user-supplied arguments.
            for (int i=0;i<argc;++i) if (position(clang_Cursor_getArgument(init,i)))
                throw unsupported(var,"nondefault signal constructor");
        }
        protocol_receivers.emplace(position(var),*kind);
        return true;
    }
    auto action=callback_protocol::action(init);
    if (action==ProtocolAction::Subscribe || action==ProtocolAction::Connect) {
        auto bus=local_id(method_base(init));
        auto expected=action==ProtocolAction::Subscribe?ProtocolReceiver::BlackboardSignal:ProtocolReceiver::BoostSignal;
        subscription_tokens[position(var)]=subscribe(init,bus,expected);
        return true;
    }
    auto source=subscription_tokens.find(copied_local(init));
    if (source!=subscription_tokens.end()) {
        if (type.kind==CXType_LValueReference || type.kind==CXType_RValueReference)
            throw unsupported(var,"subscription reference alias");
        subscription_tokens[position(var)]=source->second;
        return true;
    }
    if (summaries && summaries->receiver(type)) {
        if (init.kind!=CXCursor_CallExpr || clang_getCursorReferenced(init).kind!=CXCursor_Constructor ||
            clang_Cursor_getNumArguments(init)!=0) throw unsupported(var,"expected default summary receiver");
        callback_slots.try_emplace(position(var));
        return true;
    }
    if (pointer_kind(var)!="function" && init.kind!=CXCursor_LambdaExpr && !lambda_type(var)) return false;
    callbacks[position(var)]=make_closure(init);
    return true;
}

const PathState::Closure* PathState::invocation(Cursor expr,bool* more,unsigned* selected_id) const {
    auto c=expression_call(expr);
    if (sig_state.signals || c.kind!=CXCursor_CallExpr) return nullptr;
    auto method=clang_getCursorReferenced(c);
    auto action=callback_protocol::action(c);
    if (action==ProtocolAction::Emit || action==ProtocolAction::Notify || action==ProtocolAction::Log) {
        bool emit=action==ProtocolAction::Emit;
        auto id=local_id(emit?clang_Cursor_getArgument(c,0):method_base(c));
        if (!protocol_receivers.count(id)) return nullptr;
        int expected=emit || action==ProtocolAction::Log ? 1 : 0;
        if (clang_Cursor_getNumArguments(c)!=expected ||
            (action==ProtocolAction::Log && !callback_protocol::message(clang_Cursor_getArgument(c,0))))
            throw unsupported(c,"unsupported protocol dispatch arguments");
        const Closure* selected=nullptr;
        const auto limit=dispatch_after ? dispatch_limit : next_subscription;
        for (auto it=callback_registrations.upper_bound(dispatch_after);
             it!=callback_registrations.end() && it->first<=limit; ++it) {
            if (it->second.receiver!=id) continue;
            if (selected) {
                if (more) *more=true;
                break;
            }
            selected=&it->second.target;
            if (selected_id) *selected_id=it->first;
        }
        if (selected && clang_Cursor_isNull(selected->body)) throw unsupported(c,"empty subscribed callback");
        return selected;
    }
    if (name(method)=="operator()" && clang_Cursor_getNumArguments(c)>0) {
        auto receiver=clang_Cursor_getArgument(c,0);
        if (auto slot=sequence_element(receiver)) {
            if (clang_Cursor_isNull(slot->body)) throw unsupported(c,"empty sequence callback");
            return slot;
        }
        auto it=callbacks.find(local_id(receiver));
        if (it==callbacks.end()) return nullptr;
        if (clang_Cursor_getNumArguments(c)!=(clang_Cursor_isNull(it->second.parameter)?1:2) || clang_getCanonicalType(clang_getCursorType(c)).kind!=CXType_Void)
            throw unsupported(c,"unsupported callback invocation signature");
        if (clang_Cursor_isNull(it->second.body)) throw unsupported(c,"empty std::function invocation");
        return &it->second;
    }
    auto effect=summaries?summaries->lookup(method):nullptr;
    if (!effect || (effect->operation!=CallbackEffect::Invoke && effect->operation!=CallbackEffect::InvokeAll)) return nullptr;
    auto instance=callback_slots.find(local_id(method_base(c)));
    if (instance==callback_slots.end()) throw unsupported(c,"unresolved summary receiver");
    auto slot=instance->second.find(effect->slot);
    if (slot==instance->second.end() || slot->second.empty()) return nullptr;
    const auto& queue=slot->second;
    if (effect->operation==CallbackEffect::Invoke && queue.size()!=1)
        throw unsupported(c,"multiple targets in single-slot callback summary");
    // Summary receivers cannot be borrowed by a listener. The queue stays
    // stable for the duration of this synchronous dispatch.
    if (dispatch_after>=queue.size()) throw unsupported(c,"invalid summary dispatch index");
    const auto& target=queue[dispatch_after];
    if (clang_Cursor_isNull(target.body)) {
        if (effect->operation==CallbackEffect::Invoke) return nullptr;
        throw unsupported(c,"empty callback in invoke_all");
    }
    if (more) *more=dispatch_after+1<queue.size();
    if (selected_id) *selected_id=dispatch_after+1;
    return &target;
}

bool PathState::callback_statement(Cursor expr) {
    auto c=expression_call(expr);
    if (c.kind!=CXCursor_CallExpr) return false;
    auto method=clang_getCursorReferenced(c);
    if (sequence_statement(c)) return true;
    auto op=callback_protocol::action(c);
    if (op==ProtocolAction::Notify || op==ProtocolAction::Log || op==ProtocolAction::Emit || op==ProtocolAction::Flush) {
        auto id=local_id(op==ProtocolAction::Emit?clang_Cursor_getArgument(c,0):method_base(c));
        if (protocol_receivers.count(id)) return true;
    }
    if (op==ProtocolAction::DisconnectAll) {
        auto id=local_id(method_base(c));
        if (!protocol_receivers.count(id)) throw unsupported(c,"unknown signal receiver");
        for (auto it=callback_registrations.begin();it!=callback_registrations.end();) {
            if (it->second.receiver==id) it=callback_registrations.erase(it);
            else ++it;
        }
        return true;
    }
    if (op==ProtocolAction::Disconnect || (name(method)=="reset" && in_std(method))) {
        auto id=local_id(method_base(c));
        if (auto t=subscription_tokens.find(id);t!=subscription_tokens.end()) {
            if (clang_Cursor_getNumArguments(c)!=0) throw unsupported(c,"unsupported token reset");
            if (op==ProtocolAction::Disconnect) callback_registrations.erase(t->second);
            else { drop_subscription_local(id); subscription_tokens[id]=0; }
            return true;
        }
    }
    if (op==ProtocolAction::Connect || op==ProtocolAction::Subscribe) {
        auto id=subscribe(c,local_id(method_base(c)),op==ProtocolAction::Connect?ProtocolReceiver::BoostSignal:ProtocolReceiver::BlackboardSignal);
        if (op==ProtocolAction::Subscribe) callback_registrations.erase(id);
        return true;
    }
    if (name(method)=="operator=" && clang_Cursor_getNumArguments(c)==2) {
        auto slot=callbacks.find(local_id(clang_Cursor_getArgument(c,0)));
        if (slot!=callbacks.end()) {
            if (range_sources.count(slot->first)) throw unsupported(c,"assignment to range callback");
            slot->second=make_closure(clang_Cursor_getArgument(c,1));
            return true;
        }
    }
    auto effect=summaries?summaries->lookup(method):nullptr;
    if (!effect) {
        if (mentions_callback(c)) throw unsupported(c,"unsupported callback operation");
        return false;
    }
    auto it=callback_slots.find(local_id(method_base(c)));
    if (it==callback_slots.end()) throw unsupported(c,"unresolved summary receiver");
    if (effect->operation==CallbackEffect::Clear) it->second.erase(effect->slot);
    else if (effect->operation==CallbackEffect::Replace || effect->operation==CallbackEffect::Append) {
        auto target=make_closure(clang_Cursor_getArgument(c,0));
        auto& queue=it->second[effect->slot];
        if (effect->operation==CallbackEffect::Replace) queue.clear();
        queue.push_back(std::move(target));
    } else if (effect->operation==CallbackEffect::PopFront) {
        auto& queue=it->second[effect->slot];
        if (queue.empty()) throw unsupported(c,"pop_front on empty summary queue");
        queue.pop_front();
    }
    // A present invocation has already been scheduled by the CFG executor.
    return true;
}

void PathState::callback_roots(std::set<OwnerGroup>& out,const Closure* borrowed_by) const {
    auto retain=[&](const Closure& f) {
        for (const auto& [id,v]:f.strong) if (v.group) out.insert(*v.group);
    };
    for (const auto& [id,slots]:callback_sequences)
        if (!borrowed_by || !borrowed_by->borrowed.count(id))
            for (const auto& slot:slots) retain(slot);
    for (const auto& [id,s]:callback_registrations)
        if (!borrowed_by || !borrowed_by->borrowed.count(s.receiver)) retain(s.target);
    for (const auto& [id,f]:callbacks)
        if (!borrowed_by || !borrowed_by->borrowed.count(id)) retain(f);
    for (auto& [id,slots]:callback_slots) for (const auto& [key,queue]:slots)
        for (const auto& f:queue) retain(f);
}

bool PathState::mentions_callback(Cursor expr) const {
    if (expr.kind==CXCursor_LambdaExpr) return true;
    if (expr.kind==CXCursor_MemberRefExpr && containers.count(sequence_source(expr))) return false;
    if (expr.kind==CXCursor_DeclRefExpr) {
        auto id=local_id(expr);
        return callbacks.count(id) || member_sequences.count(id) || callback_sequences.count(id) || callback_slots.count(id) || subscription_tokens.count(id) || protocol_receivers.count(id);
    }
    for (auto child:children(expr)) if (mentions_callback(child)) return true;
    return false;
}

Cursor PathState::pending_callback(Cursor c,bool& more,unsigned& serial) const {
    auto f=invocation(c,&more,&serial);
    return f?f->body:clang_getNullCursor();
}

PathState PathState::enter_callback(Cursor site,Writebacks& writes) const {
    const Closure& f=*invocation(site);
    PathState frame=*this;
    frame.context=calls->push(context,site);
    frame.call_lines.push_back(position(site,true));
    frame.returned={};
    frame.return_site=0;
    frame.scalar_return.reset();
    frame.iterations.clear();
    frame.references.clear();
    frame.scalar_aliases.clear();
    frame.bool_snapshots.clear();
    frame.bool_arguments.clear();
    frame.raw_addresses.clear();
    frame.locals=f.strong;
    frame.weak_handles=f.weak;
    frame.scalars=f.values;
    frame.scalar_cells.clear();
    for (auto& [id,v]:frame.scalars) frame.scalar_cells.insert(id);
    callback_roots(frame.outer_roots,&f);
    for (auto& [id,slots]:containers) slots.retain(frame.outer_roots);
    frame.containers.clear();
    frame.callbacks.clear();
    frame.callback_slots.clear();
    frame.isolate_callback_storage();
    // A publisher can borrow the collection without itself naming the cells
    // borrowed by each listener. Forward the live cells until dispatch.
    auto bindings=f.borrowed;
    for (auto [id,generation]:f.borrowed) {
        auto seq=callback_sequences.find(id);
        if (seq==callback_sequences.end()) continue;
        for (const auto& target:seq->second) {
            if (target.origin!=context) continue;
            for (auto [cell,stamp]:target.borrowed) {
                auto g=generations.find(cell);
                if (g==generations.end() || g->second!=stamp) continue;
                if (f.strong.count(cell) || f.values.count(cell))
                    throw unsupported(site,"conflicting snapshot and forwarded callback reference");
                bindings.emplace(cell,stamp);
            }
        }
    }
    for (auto& [id,v]:locals)
        if (!bindings.count(id) && v.group) frame.outer_roots.insert(*v.group);
    for (auto [id,generation]:bindings) {
        auto g=generations.find(id);
        auto forwarded=forwarded_cells.find(id);
        bool visible=f.origin==context || (forwarded!=forwarded_cells.end() && forwarded->second==f.origin);
        if (!visible || g==generations.end() || g->second!=generation)
            throw unsupported(site,"dangling or out-of-frame callback reference");
        frame.forwarded_cells[id]=f.origin;
        if (callback_sequences.count(id)) {
            frame.callback_sequences.emplace(id,callback_sequences.at(id));
            writes.sequences.insert(id);
        } else if (locals.count(id)) {
            frame.locals.emplace(id,locals.at(id));
            writes.owners[id]=id;
        } else if (scalars.count(id)) {
            frame.scalars.emplace(id,scalars.at(id));
            frame.scalar_cells.insert(id);
            writes.scalars[id]=id;
        } else if (protocol_receivers.count(id)) {
            frame.protocol_receivers.emplace(id,protocol_receivers.at(id));
            for (const auto& reg:callback_registrations)
                if (reg.second.receiver==id) frame.callback_registrations.insert(reg);
            writes.receivers.insert(id);
        } else if (callbacks.count(id)) {
            frame.callbacks.emplace(id,callbacks.at(id));
            writes.functions.insert(id);
        } else throw unsupported(site,"dangling callback reference");
    }
    if (!clang_Cursor_isNull(f.parameter)) {
        auto c=expression_call(site);
        bool log=callback_protocol::action(c)==ProtocolAction::Log;
        auto arg=clang_Cursor_getArgument(c,log?0:1);
        if (callback_protocol::message_type(clang_getCursorType(f.parameter))) {
            auto msg=callback_protocol::message(arg);
            if (!msg) throw unsupported(c,"unsupported callback message argument");
            bind_message_fields(f.body,f.parameter,*msg,smt,frame.smt_path,frame.scalars);
        } else {
            if (!smt || !clang_equalTypes(clang_getCanonicalType(clang_getCursorType(f.parameter)),
                                          clang_getCanonicalType(clang_getCursorType(arg))))
                throw unsupported(c,"callback scalar parameter conversion");
            auto id=position(f.parameter);
            auto value=frame.smt->translate(arg,scalars,call_results);
            if (!value || !value->checks.empty()) throw unsupported(c,"unsupported callback scalar argument");
            frame.scalar_cells.insert(id);
            frame.scalars.emplace(id,frame.smt->define(frame.smt_path,id,value->value));
        }
    }
    frame.finish_expression();
    return frame;
}
