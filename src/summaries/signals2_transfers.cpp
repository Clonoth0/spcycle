#include "engine/path_state.hpp"

void PathState::signal_moment(const char* event,size_t instance,unsigned line) {
    if(!sig_state.signals || !sig_state.signals->recursive) return;
    using namespace json_output;
    sig_state.signal_timeline.push_back(obj({{"event",quote(event)},{"instance",number(instance)},{"depth",number(sig_state.signal_depth)},{"line",number(line)}}));
}

PathState::SignalAddress PathState::signal_address(Cursor c) {
    c=expression_call(c);
    if(c.kind==CXCursor_DeclRefExpr) return {sig_state.local_signals.at(position(clang_getCursorReferenced(c))),"signal"};
    auto loc=location(c,locals);
    return {*loc.owner,"signal:"+slot_key(loc)};
}

void PathState::signal_event(const char* event,Cursor site,const OwnerGroup& slot) {
    using namespace json_output;
    signal_moment(event,slot.instance,position(site,true));
    sig_state.signal_events.push_back(obj({{"event",quote(event)},{"line",number(position(site,true))},{"slot",number(slot.instance)}}));
}

OwnerGroup PathState::attach_slot(Cursor call,const SignalAddress& sig,Value value) {
    const auto& shape=sig_state.signals->slots.at(position(call));
    auto slot=allocate({position(call),context});
    if(!clang_Cursor_isNull(shape.capture)) write({0,slot,shape.capture},value,call);
    protocol_edge(sig.first,sig.second+"/"+std::to_string(slot.instance),Value(slot),call);
    Subscription sub{slot,shape,true,sig};
    if(!clang_Cursor_isNull(shape.handle)) {
        auto id=position(clang_getCursorReferenced(shape.handle));
        if(!sig_state.connections.count(id)) throw std::runtime_error("captured connection is outside its lifetime");
        sub.handle=id;
        sub.handle_generation=sig_state.handle_generations.at(id);
    }
    if(!clang_Cursor_isNull(shape.signal)) sub.destination=signal_address(shape.signal);
    if(!clang_Cursor_isNull(shape.guard)) {
        auto flag=scalar_value(shape.guard);
        auto yes=smt_path,no=smt_path;
        bool can_cancel=smt->check(yes,flag,position(call,true),entry_deadline);
        bool can_keep=smt->check(no,!flag,position(call,true),entry_deadline);
        if(can_cancel==can_keep) throw std::runtime_error("unresolved captured disconnect predicate");
        sub.cancel=can_cancel;
    }
    sig_state.subscriptions.push_back(sub);
    signal_event("connect",call,slot);
    return slot;
}

OwnerGroup PathState::connect_signal(Cursor call) {
    const auto& shape=sig_state.signals->slots.at(position(call));
    auto value=clang_Cursor_isNull(shape.capture)?Value{}:eval(shape.actual,locals,context);
    return attach_slot(call,signal_address(method_base(call)),value);
}

void PathState::disconnect(Subscription& s,Cursor stmt) {
    if(!s.connected) return;
    if(graph.count(s.signal.first))
        graph.at(s.signal.first).erase(s.signal.second+"/"+std::to_string(s.object.instance));
    s.connected=false;
    signal_event("disconnect",stmt,s.object);
}

bool PathState::signal_statement(Cursor stmt) {
    using namespace signals2_model;
    if(stmt.kind==CXCursor_DeclStmt) {
        auto vars=children(stmt);
        if(vars.size()!=1) return false;
        auto v=vars.front();
        auto type=record(clang_getCursorType(v));
        if(type!="boost::signals2::signal" && type!="boost::signals2::connection") return false;
        if(type=="boost::signals2::connection") ++sig_state.handle_generations[position(v)];
        auto init=expression_call(clang_Cursor_getVarDeclInitializer(v));
        if(type=="boost::signals2::connection" && method(init,"signal","connect"))
            sig_state.connections[position(v)]=connect_signal(init);
        else {
            if(init.kind!=CXCursor_CallExpr || clang_getCursorReferenced(init).kind!=CXCursor_Constructor)
                throw std::runtime_error("unreviewed signal/connection initializer");
            for(int i=0;i<clang_Cursor_getNumArguments(init);++i)
                if(!children(clang_Cursor_getArgument(init,i)).empty() || position(clang_Cursor_getArgument(init,i)))
                    throw std::runtime_error("non-default signal/connection constructor");
            if(type=="boost::signals2::signal") {
                auto g=allocate({position(v),context});
                sig_state.local_signals[position(v)]=g; locals[position(v)]=Value(g);
            } else sig_state.connections[position(v)]=std::nullopt;
        }
        return true;
    }
    if(method(stmt,"signal","connect")) {connect_signal(stmt);return true;}
    if(method(stmt,"connection","operator=")) {
        auto lhs=expression_call(clang_Cursor_getArgument(stmt,0));
        auto rhs=expression_call(clang_Cursor_getArgument(stmt,1));
        if(lhs.kind!=CXCursor_DeclRefExpr || !method(rhs,"signal","connect"))
            throw std::runtime_error("unsupported connection assignment");
        sig_state.connections.at(position(clang_getCursorReferenced(lhs)))=connect_signal(rhs);
        return true;
    }
    if(method(stmt,"connection","disconnect")) {
        auto handle=sig_state.connections.at(position(clang_getCursorReferenced(expression_call(method_base(stmt)))));
        if(handle) for(auto& s:sig_state.subscriptions) if(s.object.instance==handle->instance) disconnect(s,stmt);
        return true;
    }
    bool dispatch=method(stmt,"signal","operator()");
    if(!dispatch && !method(stmt,"signal","disconnect_all_slots")) return false;
    auto sig=signal_address(dispatch?clang_Cursor_getArgument(stmt,0):method_base(stmt));
    if(dispatch) dispatch_signal(sig,stmt);
    else for(auto& sub:sig_state.subscriptions) if(matches(sub,sig)) disconnect(sub,stmt);
    return true;
}

bool PathState::matches(const Subscription& sub,const SignalAddress& sig) const {
    return sub.connected && sub.signal.first.instance==sig.first.instance && sub.signal.second==sig.second;
}

std::optional<OwnerGroup> PathState::connection_value(const Subscription& sub) const {
    const auto id=*sub.handle;
    if(!sig_state.connections.count(id) || sig_state.handle_generations.at(id)!=sub.handle_generation)
        throw std::runtime_error("callback uses expired connection address");
    return sig_state.connections.at(id);
}

bool PathState::callback_enabled(const Subscription& sub) const {
    if(sub.shape.when_connected) {
        auto value=connection_value(sub);
        return value && std::any_of(sig_state.subscriptions.begin(),sig_state.subscriptions.end(),[&](const auto& s){
            return s.connected && graph.count(s.object) && s.object.instance==value->instance;
        });
    }
    if(sub.shape.slot_count) {
        if(!graph.count(sub.destination->first)) throw std::runtime_error("callback uses expired signal address");
        auto count=std::count_if(sig_state.subscriptions.begin(),sig_state.subscriptions.end(),[&](const auto& s){return matches(s,*sub.destination);});
        return static_cast<unsigned long long>(count)==*sub.shape.slot_count;
    }
    return true;
}

void PathState::capture_effect(const Subscription& sub,Cursor dispatch) {
    if(clang_Cursor_isNull(sub.shape.capture)) return;
    auto target=read({0,sub.object,sub.shape.capture});
    if(!target.group || !graph.count(*target.group)) {
        if(!sub.shape.guarded) throw std::runtime_error("required signal executor expired");
        signal_event("expired_skip",dispatch,sub.object);
    } else if(!clang_Cursor_isNull(sub.shape.nested)) {
        if(!graph.count(sub.destination->first)) throw std::runtime_error("callback uses expired signal address");
        attach_slot(sub.shape.nested,*sub.destination,target);
    } else {
        auto cell=borrowed_cell({0,*target.group,sub.shape.counter},dispatch);
        auto old=scalars.at(cell);
        auto term=binary_integer(CXBinaryOperator_Add,{old,{}},{old.ctx().bv_val(1,32),{}},
                                 IntegerType{32,true},IntegerType{32,true},position(dispatch,true));
        scalar_store(cell,checked(*term));
        ++sig_state.delivered;
        if(!sub.shape.guarded || !sig_state.observed_targets.count(target.group->instance))
            sig_state.delivery_obligations.insert(std::to_string(sig_state.signal_events.size())+"/"+std::to_string(position(dispatch))+"/"+std::to_string(sub.object.instance));
        signal_event("delivered",dispatch,sub.object);
    }
}

void PathState::dispatch_signal(const SignalAddress& signal,Cursor call) {
    // Each invocation snapshots the upper bound, while connection flags and
    // slot roots are shared. Indices survive vector growth on nested connect.
    struct Frame {
        SignalAddress signal;
        Cursor call;
        size_t end,next=0;
        std::optional<size_t> active;
        bool acquired_pin=false;
    };
    std::vector<Frame> frames;
    auto push=[&](const SignalAddress& sig,Cursor site) {
        if(!graph.count(sig.first)) throw std::runtime_error("callback uses expired signal address");
        size_t depth=context.size()+frames.size()+2;
        if(depth>calls->limit) throw PathLimit("max_call_depth");
        calls->peak=std::max(calls->peak,depth);
        frames.push_back({sig,site,sig_state.subscriptions.size()});
        sig_state.signal_depth=frames.size();
        if(sig_state.signal_depth>1) signal_moment("enter",sig.first.instance,position(site,true));
    };
    push(signal,call);
    while(!frames.empty()) {
        if(Clock::now()>=entry_deadline) throw PathLimit("analysis_timeout");
        auto& frame=frames.back();
        sig_state.signal_site=position(frame.call,true);
        if(frame.active) {
            const auto sub=sig_state.subscriptions[*frame.active];
            // A plain write follows nested dispatch; an installer performs its
            // capture read before dispatch and never repeats it on resume.
            if(clang_Cursor_isNull(sub.shape.nested)) capture_effect(sub,frame.call);
            if(frame.acquired_pin) lock_temporaries.erase(sub.object);
            frame.active.reset();
            release();
            continue;
        }
        if(frame.next==frame.end) {
            if(sig_state.signal_depth>1) signal_moment("leave",frame.signal.first.instance,sig_state.signal_site);
            frames.pop_back();
            sig_state.signal_depth=frames.size();
            continue;
        }
        size_t index=frame.next++;
        const auto sub=sig_state.subscriptions[index];
        if(!matches(sub,frame.signal) || !callback_enabled(sub)) continue;
        frame.active=index;
        frame.acquired_pin=lock_temporaries.insert(sub.object).second;
        if(sub.handle && sub.cancel) {
            auto remove=connection_value(sub);
            if(remove) for(auto& other:sig_state.subscriptions)
                if(other.object.instance==remove->instance) disconnect(other,sub.shape.disconnect);
            release();
        }
        if(!clang_Cursor_isNull(sub.shape.nested)) capture_effect(sub,frame.call);
        if(!clang_Cursor_isNull(sub.shape.reenter)) push(*sub.destination,sub.shape.reenter);
    }
}

void PathState::signal_expiry(Cursor call) {
    using namespace json_output;
    if(!sig_state.signals->deadlines.count(position(call))) return;
    auto receiver=expression_call(method_base(call));
    auto id=position(clang_getCursorReferenced(receiver));
    auto target=weak_handles.at(id);
    if(!target.group || !smt) throw std::runtime_error("signal expiry requires resolved observer and SMT");
    bool live=graph.count(*target.group);
    bool external=std::any_of(locals.begin(),locals.end(),[&](const auto& item){
        return item.second.group && item.second.group->instance==target.group->instance;
    });
    if(!external) sig_state.observed_targets.insert(target.group->instance);
    bool overdue=live && !external;
    std::set<std::string> holders;
    if(overdue) for(const auto& s:sig_state.subscriptions) if(s.connected && graph.count(s.object) && !clang_Cursor_isNull(s.shape.capture)) {
        Location loc{0,s.object,s.shape.capture};
        auto held=read(loc);
        if(held.group && held.group->instance==target.group->instance &&
           pointer_kind(s.shape.capture)=="shared_ptr" && !weakened(loc))
            holders.insert(field_id(s.shape.capture));
    }
    if(overdue && holders.empty()) throw std::runtime_error("signal deadline has another live owner");
    protocol_obligations.insert(holders.begin(),holders.end());
    sig_state.signal_points.push_back(obj({{"verdict",quote(overdue?"confirmed":"satisfied")},
        {"expired",live?"false":"true"},{"external_owner",external?"true":"false"},
        {"site",obj({{"observer_line",number(position(call,true))},{"target_instance",number(target.group->instance)},
                     {"input",input_model()}})},{"holders",strings({holders.begin(),holders.end()})}}));
    if(overdue && variant) variant->fail("released_at_deadline","signal_observer",position(call,true),input_model(),"captured target still alive");
    call_results.insert_or_assign(position(call),smt->boolean(!live));
}

void PathState::at_release_site(unsigned line) {sig_state.signal_site=line;}

const std::vector<std::string>& PathState::signal_deadlines() const { return sig_state.signal_points; }

std::string PathState::signal_coverage() const {
    using namespace json_output;
    return obj({{"input",input_model()},{"required_deliveries",strings({sig_state.delivery_obligations.begin(),sig_state.delivery_obligations.end()})}});
}

std::string PathState::signal_trace() const {
    using namespace json_output;
    return obj({{"input",input_model()},{"delivered",number(sig_state.delivered)},{"events",array(sig_state.signal_events)},
                {"timeline",array(sig_state.signal_timeline)},{"disposals",array(sig_state.signal_disposals)},{"observers",array(sig_state.signal_points)},{"business",signal_coverage()}});
}
