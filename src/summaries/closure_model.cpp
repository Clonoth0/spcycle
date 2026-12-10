#include "engine/path_state.hpp"

// Only automatic receiver and function objects have a modeled storage lifetime.
namespace {
unsigned local_id(Cursor expr) {
    auto c=expression_call(expr);
    return c.kind==CXCursor_DeclRefExpr ? position(clang_getCursorReferenced(c)) : 0;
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
}

PathState::Closure PathState::make_closure(Cursor expr) {
    auto c=expression_call(expr);
    if (function_constructor(c)) {
        const auto n=clang_Cursor_getNumArguments(c);
        if (n==0) return {};
        if (n==1) return make_closure(clang_Cursor_getArgument(c,0));
    }
    if (c.kind==CXCursor_CXXNullPtrLiteralExpr) return {};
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
        else if (child.kind==CXCursor_ParmDecl) throw unsupported(c,"callback parameters unsupported");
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
            if ((!locals.count(id) && !scalars.count(id)) || references.count(id) || scalar_aliases.count(id))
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

bool PathState::callback_declaration(Cursor var) {
    auto init=expression_call(clang_Cursor_getVarDeclInitializer(var));
    auto type=clang_getCanonicalType(clang_getCursorType(var));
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

const PathState::Closure* PathState::invocation(Cursor expr) const {
    auto c=expression_call(expr);
    if (signals || c.kind!=CXCursor_CallExpr) return nullptr;
    auto method=clang_getCursorReferenced(c);
    if (name(method)=="operator()" && clang_Cursor_getNumArguments(c)>0) {
        auto it=callbacks.find(local_id(clang_Cursor_getArgument(c,0)));
        if (it==callbacks.end()) return nullptr;
        if (clang_Cursor_getNumArguments(c)!=1 || clang_getCanonicalType(clang_getCursorType(c)).kind!=CXType_Void)
            throw unsupported(c,"only nullary void callback invocation supported");
        if (clang_Cursor_isNull(it->second.body)) throw unsupported(c,"empty std::function invocation");
        return &it->second;
    }
    auto effect=summaries?summaries->lookup(method):nullptr;
    if (!effect || effect->operation!=CallbackEffect::Invoke) return nullptr;
    auto instance=callback_slots.find(local_id(method_base(c)));
    if (instance==callback_slots.end()) throw unsupported(c,"unresolved summary receiver");
    auto slot=instance->second.find(effect->slot);
    return slot==instance->second.end()?nullptr:&slot->second;
}

bool PathState::callback_statement(Cursor expr) {
    auto c=expression_call(expr);
    if (c.kind!=CXCursor_CallExpr) return false;
    auto method=clang_getCursorReferenced(c);
    if (name(method)=="operator=" && clang_Cursor_getNumArguments(c)==2) {
        auto slot=callbacks.find(local_id(clang_Cursor_getArgument(c,0)));
        if (slot!=callbacks.end()) {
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
    else if (effect->operation==CallbackEffect::Replace)
        it->second[effect->slot]=make_closure(clang_Cursor_getArgument(c,0));
    // A present invocation has already been scheduled by the CFG executor.
    return true;
}

void PathState::callback_roots(std::set<OwnerGroup>& out) const {
    auto retain=[&](const Closure& f) {
        for (const auto& [id,v]:f.strong) if (v.group) out.insert(*v.group);
    };
    for (auto& [id,f]:callbacks) retain(f);
    for (auto& [id,slots]:callback_slots) for (auto& [key,f]:slots) retain(f);
}

bool PathState::mentions_callback(Cursor expr) const {
    if (expr.kind==CXCursor_LambdaExpr) return true;
    if (expr.kind==CXCursor_DeclRefExpr) {
        auto id=local_id(expr);
        return callbacks.count(id) || callback_slots.count(id);
    }
    for (auto child:children(expr)) if (mentions_callback(child)) return true;
    return false;
}

Cursor PathState::pending_callback(Cursor c) const {
    auto f=invocation(c);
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
    callback_roots(frame.outer_roots);
    for (auto& [id,slots]:containers) slots.retain(frame.outer_roots);
    frame.containers.clear();
    frame.callbacks.clear();
    frame.callback_slots.clear();
    for (auto& [id,v]:locals)
        if (!f.borrowed.count(id) && v.group) frame.outer_roots.insert(*v.group);
    for (auto& [id,generation]:f.borrowed) {
        auto g=generations.find(id);
        if (f.origin!=context || g==generations.end() || g->second!=generation)
            throw unsupported(site,"dangling or out-of-frame callback reference");
        if (locals.count(id)) {
            frame.locals.emplace(id,locals.at(id));
            writes.owners[id]=id;
        } else if (scalars.count(id)) {
            frame.scalars.emplace(id,scalars.at(id));
            frame.scalar_cells.insert(id);
            writes.scalars[id]=id;
        } else throw unsupported(site,"dangling callback reference");
    }
    frame.finish_expression();
    return frame;
}
