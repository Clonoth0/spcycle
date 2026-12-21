#pragma once
#include "core/types.hpp"
#include "summaries/container_model.hpp"

#include <clang-c/CXCompilationDatabase.h>
#include <clang-c/Index.h>
#include <algorithm>
#include <deque>
#include <chrono>
#include <memory>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <z3++.h>
#include <iostream>
#include <iomanip>
#include <map>
#include <limits>
#include <set>
#include <regex>
#include <optional>
#include <sstream>
#include <tuple>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <poll.h>
#include <unistd.h>
#include <cerrno>
#endif
#include "static_factory.hpp"
#include "constructor.hpp"
#include "spdlog_schedule.hpp"
#include "blackboard.hpp"
#include "blackboard_cleanup.hpp"
#include "blackboard_implementation.hpp"
#include "signals2_model.hpp"
#include "summaries/protocol_states.hpp"
#include "field_usage.hpp"
#include "symbolic_constraints.hpp"
#include "diagnostics.hpp"
#include "repair_verification.hpp"
#include "recovery_contracts.hpp"

#include "smt_solver.hpp"
#include "joint_repair.hpp"
#include "cegis.hpp"
// Nullary forwarding functions are evaluated as a bounded stack of return calls.
class FactorySummaries {
    std::set<std::string> checked_default_types;
public:
    OwnerGroup default_allocation(Cursor call,const Context& context) {
        try { validate_default_allocation(allocated_type(call),checked_default_types); }
        catch (const std::runtime_error& e) {
            throw std::runtime_error("make_shared on line "+std::to_string(position(call,true))+": "+e.what());
        }
        return OwnerGroup{position(call),context};
    }
    std::set<std::string> constructor_evidence;
    std::map<std::string,StaticFactory> static_factories;
    const StaticFactory& static_summary(Cursor fn) {
        auto key=field_id(fn);
        auto it=static_factories.find(key);
        if (it==static_factories.end()) it=static_factories.emplace(key,summarize_static_factory(fn)).first;
        return it->second;
    }
    std::optional<OwnerGroup> resolve(Cursor call, Context context, CallBounds& calls) {
        while (true) {
            context = calls.push(std::move(context), call);
            auto fn = clang_getCursorDefinition(clang_getCursorReferenced(call));
            if (!clang_Location_isFromMainFile(clang_getCursorLocation(fn)))
                throw std::runtime_error("expected visible factory");
            Cursor expr = clang_getNullCursor();
            for (auto child : children(fn)) if (child.kind == CXCursor_CompoundStmt) {
                auto stmts = children(child);
                if (stmts.size() == 1 && stmts.front().kind == CXCursor_ReturnStmt) {
                    auto values = children(stmts.front());
                    if (values.size() == 1) expr = values.front();
                }
            }
            while (!clang_Cursor_isNull(expr)) {
                if (expr.kind == CXCursor_CallExpr &&
                    clang_getCursorReferenced(expr).kind == CXCursor_Constructor &&
                    pointer_kind(expr) == "shared_ptr") {
                    int n = clang_Cursor_getNumArguments(expr);
                    if (n == 0) return {};
                    if (n == 1) { expr = clang_Cursor_getArgument(expr,0); continue; }
                }
                if (expr.kind == CXCursor_UnexposedExpr || expr.kind == CXCursor_ParenExpr) {
                    auto parts = children(expr);
                    if (parts.size() == 1) { expr = parts.front(); continue; }
                }
                break;
            }
            if (expr.kind == CXCursor_CXXNullPtrLiteralExpr) return {};
            auto target = clang_getCursorReferenced(expr);
            if (expr.kind != CXCursor_CallExpr || clang_Cursor_getNumArguments(expr) != 0)
                throw std::runtime_error("expected a single nullary factory return in " + name(fn));
            if (name(target) == "make_shared" && in_std(target)) {
                return default_allocation(expr,context);
            }
            if (target.kind != CXCursor_FunctionDecl) throw std::runtime_error("unsupported factory target");
            call = expr;
        }
    }
};

#include "constraints/constraint_backend.hpp"
class PathState {
    friend class IntervalBackend;
    friend class SmtBackend;
public:
    Slots locals;
    std::map<unsigned, unsigned long long> iterations;
    Escapes escaped;
    Context context;
    Context call_lines;
    std::map<unsigned, Predicate> bool_arguments;
    std::map<unsigned, bool> guards;
    std::map<unsigned, std::string> guard_names;
    Value returned;
    unsigned return_site=0;
    std::set<OwnerGroup> allocated;
private:
    VariantCheck* variant;
    std::set<unsigned> events;
    // Strong temporaries live through the caller's full-expression, including
    // any intervening helper calls and short-circuit operands.
    std::set<OwnerGroup> temporary_owners;
    bool strengthened(const Location& slot) const;
    bool weakened(const Location& slot) const {
        return variant && slot.owner && pointer_kind(slot.field)=="shared_ptr" && variant->selected.count(field_id(slot.field));
    }
    SmtSolver* smt;
    SmtPath smt_path;
    ScalarEnv scalars, call_results;
    std::set<unsigned> scalar_cells;
    std::map<unsigned,unsigned> scalar_aliases;
    unsigned scalar_cell(unsigned id) const {
        auto it=scalar_aliases.find(id);
        return it==scalar_aliases.end() ? id : it->second;
    }
    void invalidate_scalar(unsigned id) {
        auto cell=scalar_cell(id);
        scalars.erase(cell);
        for (auto [alias,target] : scalar_aliases) if (target==cell) scalars.erase(alias);
    }
    void replace_scalar(unsigned id,const z3::expr& value) {
        auto cell=scalar_cell(id);
        scalars.insert_or_assign(cell,value);
        for (auto [alias,target] : scalar_aliases)
            if (target==cell) scalars.insert_or_assign(alias,value);
    }
    std::optional<z3::expr> scalar_return;
    Clock::time_point entry_deadline;

    z3::expr checked(ScalarExpr term) {
        for (const auto& guard : term.checks) {
            auto safe = guard.safe.simplify();
            if (safe.is_true()) continue;
            auto bad = smt_path;
            if (smt->check(bad,!safe,guard.line,entry_deadline)) {
                smt->undefined.try_emplace({guard.line,guard.reason},bad.witness);
                if (!smt->check(smt_path,safe,guard.line,entry_deadline)) throw NoNormalReturn{};
            }
        }
        return term.value;
    }
    z3::expr scalar_value(Cursor c) {
        auto term = smt->translate(c,scalars,call_results);
        if (!term) throw std::runtime_error("unsupported scalar expression on line " + std::to_string(position(c,true)));
        return checked(*term);
    }
    // Evaluate a complete initializer, assignment RHS or return expression. An
    // isolated ++/-- has a sequenced store and a distinct pre/post value.
    z3::expr assigned_value(Cursor expr) {
        auto c=expression_call(expr);
        auto op=clang_getCursorUnaryOperatorKind(c);
        bool post=op==CXUnaryOperator_PostInc || op==CXUnaryOperator_PostDec;
        bool pre=op==CXUnaryOperator_PreInc || op==CXUnaryOperator_PreDec;
        if (!(pre || post)) return scalar_value(expr);
        auto lhs=children(c).at(0);
        auto old=scalar_value(lhs);
        update_scalar(c);
        return convert_integer(post ? old : scalar_value(lhs),*integer_type(c),*integer_type(expr));
    }
    void scalar_store(unsigned id, z3::expr value) {
        replace_scalar(id,smt->define(smt_path,id,value));
        scalar_cells.insert(id);
    }
    bool update_scalar(Cursor c);

    CallBounds* calls;
    Cursor entry_function;
    std::map<unsigned,IntegerDomain> integer_inputs;
    OwnerGroup allocate(OwnerGroup obj) {
        obj.instance = allocated.size() + 1;
        graph.try_emplace(obj);
        allocated.insert(obj);
        return obj;
    }
    std::map<OwnerGroup, Fields> graph;
    FactorySummaries* factories;
    // One cell per main-file declaration, shared across activations on a
    // single path. Branches copy the cells along with the rest of PathState.
    Slots static_owners;
    void declare_static_owner(Cursor var);
    std::set<OwnerGroup> outer_roots;
    std::map<unsigned, Location> references;

    Location local_slot(unsigned id) const {
        auto ref = references.find(id);
        if (ref != references.end()) return ref->second;
        return {id, {}, clang_getNullCursor()};
    }
    // Slots distinguish embedded subobjects; weakening still uses the field USR.
    std::map<OwnerGroup,std::map<std::string,Value>> field_values;
    static std::string slot_key(const Location& slot) {
        std::string key;
        for (const auto& field : slot.path) key+=field+"/";
        return key+field_id(slot.field);
    }
    // Only active while binding sibling arguments. Identify a slot by its
    // storage, not the control block currently stored in it.
    struct ArgumentAccess {
        unsigned line;
        int index;
        std::map<std::pair<size_t,std::string>,std::pair<int,bool>> accesses;
    };
    std::optional<ArgumentAccess> evaluating_args;
    void note_access(const Location& slot,bool writing);
    Value read(Location slot) {
        if (evaluating_args) note_access(slot,false);
        if (!slot.owner) {
            if (auto w=weak_handles.find(slot.local);w!=weak_handles.end()) return w->second;
            if (auto it=static_owners.find(slot.local); it!=static_owners.end()) return it->second;
            if (auto it=elements.find(slot.local); it!=elements.end()) return it->second.value;
            if (!locals.count(slot.local)) throw std::runtime_error("invalidated smart pointer reference");
            return locals.at(slot.local);
        }
        if (!graph.count(*slot.owner)) throw std::runtime_error("reference to a destroyed smart pointer field");
        auto& values=field_values[*slot.owner];
        auto it=values.find(slot_key(slot));
        return it==values.end() ? Value{} : it->second;
    }

    Value load_owner(Location slot,Cursor site) {
        auto value=read(slot);
        if (!weakened(slot)) return value;
        bool live=value.group && graph.count(*value.group);
        using namespace json_output;
        variant->locks.insert(obj({{"field_id",quote(field_id(slot.field))},{"line",number(position(site,true))},
            {"acquired",live?"true":"false"},{"witness",input_model()}}));
        if (!live) return {};
        // The consumer owns this lock result. observe_handle pins it only
        // when it is materialized separately from its destination.
        return value;
    }
    void write(Location slot, Value rhs, Cursor source) {
        if (evaluating_args) note_access(slot,true);
        if (!slot.owner) {
            if (auto w=weak_handles.find(slot.local);w!=weak_handles.end()) w->second=rhs;
            else if (auto it=static_owners.find(slot.local); it!=static_owners.end()) it->second=rhs;
            else if (auto it=elements.find(slot.local); it!=elements.end()) {
                require_stable_range(it->second.container,source);
                it->second.value=rhs;
            } else if (auto it=locals.find(slot.local);it!=locals.end()) it->second=rhs;
            else throw std::runtime_error("invalidated smart pointer reference");
            return;
        }
        if (!graph.count(*slot.owner)) throw std::runtime_error("reference to a destroyed smart pointer field");
        auto key=slot_key(slot);
        field_values[*slot.owner][key]=rhs;
        auto kind=pointer_kind(slot.field);
        if ((kind=="weak_ptr" && !strengthened(slot)) || weakened(slot)) return;
        if (kind!="shared_ptr" && kind!="weak_ptr") throw std::runtime_error("expected smart pointer field");
        auto& edges=graph.at(*slot.owner)[key];
        edges.clear();
        if (rhs.group) edges.push_back({*rhs.group,name(slot.field),position(source,true),call_lines,
                                       slot.field,clang_getCursorLocation(source),rhs.stored,slot.path});
    }

    std::set<unsigned> trees; // locals whose Tree aggregate retains a root blackboard
    std::map<unsigned,bool> bool_snapshots;
    std::map<unsigned,std::optional<StoredAddress>> raw_addresses;
    struct Closure {
        Cursor body=clang_getNullCursor();
        Cursor parameter=clang_getNullCursor();
        Slots strong, weak;
        ScalarEnv values;
        std::map<unsigned,unsigned> borrowed; // local declaration -> generation at capture
        Context origin;
    };
    const LibrarySummaries* summaries=nullptr;
    std::map<unsigned,Closure> callbacks;
    std::map<unsigned,std::deque<Closure>> callback_sequences;
    std::map<unsigned,unsigned> range_sources; // iteration variable -> sequence
    std::map<unsigned,Context> forwarded_cells;
    struct SequenceIndex { unsigned source; size_t index; };
    std::optional<SequenceIndex> sequence_index(Cursor) const;
    const Closure* sequence_element(Cursor) const;
    bool sequence_statement(Cursor);
    void require_stable_range(unsigned,Cursor) const;
    std::map<unsigned,std::map<std::string,std::deque<Closure>>> callback_slots;
    std::map<unsigned,unsigned> generations;
    Closure make_closure(Cursor);
    struct CallbackRegistration {
        unsigned receiver;
        callback_protocol::Receiver kind;
        Closure target;
    };
    std::map<unsigned,callback_protocol::Receiver> protocol_receivers;
    std::map<unsigned,CallbackRegistration> callback_registrations; // increasing IDs preserve connection order
    std::map<unsigned,unsigned> subscription_tokens;
    unsigned next_subscription=0, dispatch_after=0, dispatch_limit=0;
    void drop_subscription_local(unsigned);
    void isolate_callback_storage();
    unsigned subscribe(Cursor,unsigned,callback_protocol::Receiver);
    const Closure* invocation(Cursor,bool* more=nullptr,unsigned* selected_id=nullptr) const;
    bool callback_declaration(Cursor);
    bool callback_statement(Cursor);
    void callback_roots(std::set<OwnerGroup>&,const Closure* borrowed_by=nullptr) const;
    bool mentions_callback(Cursor) const;
    std::map<unsigned,ContainerSlots> containers;
    std::map<unsigned,ContainerCell> elements;
    // Member containers and element cells share one synthetic id space.
    std::map<unsigned,std::map<std::string,unsigned>> member_sequences;
    unsigned next_member=~0u;
    unsigned sequence_source(Cursor) const;
    unsigned container_receiver(Cursor) const;
    ContainerSlots* local_container(Cursor);
    unsigned element_slot(Cursor);
    unsigned new_element(unsigned,Value);
    void declare_container(Cursor,Cursor);
    void clear_container(ContainerSlots&);
    void drop_container(unsigned);
    void container_roots(std::set<OwnerGroup>&,const std::map<unsigned,unsigned>* borrowed=nullptr) const;
    static long long constant_container_key(Cursor);
    bool container_statement(Cursor);
    Slots weak_handles;  // observers are not roots
    std::map<OwnerGroup,Value> parents; // rootBlackboard navigation, including weak parents
    std::map<OwnerGroup,std::map<std::string,std::string>> key_types;

    Cursor receiver(Cursor call) const {
        auto parts=children(call);
        if (parts.empty()) throw std::runtime_error("missing method receiver");
        return parts.front();
    }
    Cursor method_base(Cursor call) const {
        auto member=receiver(call);
        for (auto part : children(member)) if (clang_isExpression(part.kind)) return part;
        throw std::runtime_error("unsupported method receiver on line "+std::to_string(position(call,true)));
    }
    Value lock_weak(Cursor call) {
        auto weak=eval(method_base(call),locals,context);
        return weak.group && graph.count(*weak.group) ? weak : Value{};
    }
    OwnerGroup board_receiver(Cursor call);
    OwnerGroup key_owner(Cursor call, std::string& key);
    Value board_get(Cursor call, bool output=false);
    void board_store(Cursor call);

    std::optional<bool> observer_comparison(Cursor expr);
    // Account for ownership effects even when the scalar result is unused.
    bool observation(Cursor c);

    Value tree_value(Cursor expr);

    ProtocolCacheState cache_state;
    SpdlogProtocolState spd_state;
    Signals2ProtocolState sig_state;
    BlackboardProtocolState bt_state;

    using CacheKey = ProtocolCacheState::CacheKey;
    using CacheSlot = ProtocolCacheState::CacheSlot;
    using CacheDeltas = ProtocolCacheState::CacheDeltas;
    using Subscription = Signals2ProtocolState::Subscription;
    using SignalAddress = Signals2ProtocolState::SignalAddress;

    // Scalar borrows never contribute graph edges. The owner's allocation, field
    // path, scalar cell and activation identify an address independently of value.
    struct ScalarBorrow { unsigned cell; Context frame; bool alive; };
    std::map<std::pair<OwnerGroup,std::string>,ScalarBorrow> scalar_borrows;

    bool store_scalar_borrow(Cursor stmt);
    unsigned borrowed_cell(Location field,Cursor site) const;

    std::string cache_info(const CacheKey& key,const CacheSlot& slot) const;
    void cache_event(const CacheKey& key,const CacheSlot& slot,const std::string& action);
    void cache_store(CacheSite site,const OwnerGroup& pool,Value rhs,CacheDeltas* deltas=nullptr,
                     const std::string* actual_key=nullptr);
    std::vector<CacheKey> cache_teardown_order(CacheStorage storage,size_t owner) const;
    Value clear_cache(const CacheKey& key,const char* event);
    std::set<OwnerGroup> persistent_roots() const;
    // Identify the holding slot using live strong edges at the observation, including
    // indirect retention such as a cached logger that owns a sink.
    std::vector<std::string> cache_paths(Value watched,Cursor& cause);
    void check_observer(const std::string& metric,bool satisfied,Cursor site,Value watched,Cursor fallback);
    void visit_expiry(Cursor node,const std::string& requested="",bool invert=false);

    void protocol_event(const OwnerGroup& pool,const std::string& action,const std::string& detail="");
    static Cursor named_member(Cursor record,const std::string& label);
    void protocol_edge(const OwnerGroup& owner,const std::string& slot,const Value& value,Cursor site);
    std::optional<Value> spdlog_allocation(Cursor call,const Slots& bindings,const Context& ctx);
    // A dequeued message keeps the worker_ptr field alive through dispatch. Its
    // destruction then releases that field before dispatching the next message.
    std::optional<OwnerGroup> drain_message(const OwnerGroup& pool,CacheDeltas* deltas=nullptr);
    bool spdlog_statement(Cursor stmt);

    void signal_moment(const char* event,size_t instance,unsigned line);
    SignalAddress signal_address(Cursor c);
    void signal_event(const char* event,Cursor site,const OwnerGroup& slot);
    OwnerGroup attach_slot(Cursor call,const SignalAddress& sig,Value value);
    OwnerGroup connect_signal(Cursor call);
    void disconnect(Subscription& s,Cursor stmt);
    bool signal_statement(Cursor stmt);
    bool matches(const Subscription& sub,const SignalAddress& sig) const;
    std::optional<OwnerGroup> connection_value(const Subscription& sub) const;
    bool callback_enabled(const Subscription& sub) const;
    void capture_effect(const Subscription& sub,Cursor dispatch);
    void dispatch_signal(const SignalAddress& signal,Cursor call);
    void signal_expiry(Cursor call);
public:
    void at_release_site(unsigned line);
    const std::vector<std::string>& signal_deadlines() const;
    std::string signal_coverage() const;
    std::string signal_trace() const;
private:

    void board_alias(Cursor site,const char* operation,const Value& value,const char* kind);
    Value board_parent(OwnerGroup board) const;
    Value navigate_parent(Cursor call);
    std::optional<StoredAddress> navigate_root(Cursor call);
    Value lookup_entry(Cursor call);
    void store_entry(Cursor site,const OwnerGroup& board,const std::string& key,Value payload);
    void lock_entry(Cursor var,Cursor call);

    Value construct_owner(Cursor call,const Slots& bindings,const Context& ctx);

    static std::string constructor_binding_record(Cursor call,Cursor field,Cursor formal,Cursor arg,bool supplied,const std::string& effect) {
        using namespace json_output;
        return obj({{"allocation",Diagnostics::location(clang_getCursorLocation(call))},
                    {"field",quote(name(field))},{"declaration",Diagnostics::location(clang_getCursorLocation(field))},
                    {"parameter",quote(name(formal))},{"argument",Diagnostics::location(clang_getCursorLocation(arg))},
                    {"default_argument",supplied?"false":"true"},{"effect",quote(effect)}});
    }

    Value eval(Cursor expr, const Slots& locals, std::vector<unsigned> context);
    Value observe_handle(Cursor expr,const Slots& bindings,const Context& ctx);

    static bool std_call(Cursor expr,const char* label) {
        return expr.kind==CXCursor_CallExpr && name(expr)==label && in_std(clang_getCursorReferenced(expr));
    }
    [[noreturn]] static void unsupported_alias(Cursor expr) {
        throw std::runtime_error("unsupported_owner_aliasing on line "+std::to_string(position(expr,true)));
    }
    StoredAddress live_address(const Value& handle,Cursor access) {
        if (!handle.stored) throw EmptyOwner(position(access,true));
        if (!graph.count(handle.stored->allocation)) throw std::runtime_error("dangling stored pointer on line "+std::to_string(position(access,true)));
        return *handle.stored;
    }
    // Resolve the Clang lvalue, preserving its containing allocation and the
    // sequence of embedded field declarations. operator-> supplies its stored address.
    static Cursor address_operand(Cursor expr) {
        while (expr.kind==CXCursor_UnexposedExpr || expr.kind==CXCursor_ParenExpr) {
            auto parts=children(expr);
            if (parts.size()!=1) unsupported_alias(expr);
            auto from=clang_getCanonicalType(clang_getCursorType(parts.front()));
            auto to=clang_getCanonicalType(clang_getCursorType(expr));
            if (from.kind==CXType_Pointer && to.kind==CXType_Pointer &&
                !preserves_address(clang_getPointeeType(from),clang_getPointeeType(to))) unsupported_alias(expr);
            expr=parts.front();
        }
        return expr;
    }
    StoredAddress subobject(Cursor expr,const Slots& bindings);
    static bool preserves_address(CXType from,CXType to) {
        from=clang_getUnqualifiedType(clang_getCanonicalType(from));
        to=clang_getUnqualifiedType(clang_getCanonicalType(to));
        return to.kind==CXType_Void || clang_equalTypes(from,to);
    }
    std::optional<StoredAddress> raw_pointer(Cursor expr,const Slots& bindings);
    Location location(Cursor expr, const Slots& bindings);
    std::optional<Location> reference_location(Cursor);
    Value consume(Cursor arg,Cursor callee,const Slots& bindings) {
        auto formal=clang_Cursor_getArgument(callee,0);
        bool transfers=clang_getCanonicalType(clang_getCursorType(formal)).kind==CXType_RValueReference;
        auto moved=expression_call(arg);
        // A forwarding reference (e.g. emplace_back) can be const P&&.
        // Constructing a shared_ptr from that expression copies the handle.
        if (transfers && std_call(moved,"move") && clang_Cursor_getNumArguments(moved)==1 &&
            !clang_isConstQualifiedType(clang_getCanonicalType(clang_getCursorType(moved)))) {
            auto slot=location(clang_Cursor_getArgument(moved,0),bindings);
            auto value=read(slot);
            write(slot,{},moved);
            return value;
        }
        return eval(arg,bindings,context);
    }
    // Non-owner data has no points-to cell. Only discard evaluation when it
    // cannot itself call user code, store an owner or rebind a pointer.
    static bool passive(Cursor c) {
        switch (c.kind) {
        case CXCursor_DeclRefExpr: case CXCursor_IntegerLiteral:
        case CXCursor_StringLiteral: case CXCursor_FloatingLiteral:
        case CXCursor_CharacterLiteral: case CXCursor_CXXBoolLiteralExpr:
        case CXCursor_CXXNullPtrLiteralExpr: return true;
        case CXCursor_UnexposedExpr: case CXCursor_ParenExpr: {
            auto parts=children(c);
            return parts.size()==1 && passive(parts.front());
        }
        default: return false;
        }
    }

    static bool contains_call(Cursor c) {
        if (c.kind==CXCursor_CallExpr) return true;
        for (auto part : children(c)) if (contains_call(part)) return true;
        return false;
    }
    bool mentions_container(Cursor expr) const {
        if (expr.kind==CXCursor_DeclRefExpr && (containers.count(slot_id(clang_getCursorReferenced(expr))) ||
            member_sequences.count(slot_id(clang_getCursorReferenced(expr))))) return true;
        for (auto child:children(expr)) if (mentions_container(child)) return true;
        return false;
    }
    bool mentions_owner(Cursor expr) const {
        if (pointer_kind(expr)=="shared_ptr") return true;
        if (expr.kind==CXCursor_DeclRefExpr) {
            auto id=slot_id(clang_getCursorReferenced(expr));
            if (containers.count(id) || member_sequences.count(id) || (locals.count(id) && !trees.count(id)) || static_owners.count(id) || references.count(id)) return true;
        }
        for (auto child : children(expr)) if (mentions_owner(child)) return true;
        return false;
    }

    // An unrelated library expression may hide ownership in an aggregate.
    // Record the loss of coverage even when no tracked handle is an operand.
    void escape_tree_operands(Cursor expr, unsigned site);

    bool opaque_nonowner_expression(Cursor expr);
    void bind_owner(unsigned id, CXType type, Cursor arg);

public:
    PathState(CallBounds& bounds, FactorySummaries& cache, Cursor entry, SmtSolver* solver, Clock::time_point deadline,VariantCheck* verification,bool fenced=false,const BlackboardImplementation* board=nullptr,const CacheModel* caches=nullptr,const signals2_model::Model* signal_model=nullptr,const LibrarySummaries* library=nullptr)
        : variant(verification), smt(solver), smt_path(solver ? solver->initial() : SmtPath{}), entry_deadline(deadline), calls(&bounds), entry_function(entry), factories(&cache) {
        summaries=library;
        spd_state.spdlog_protocol=fenced;
        bt_state.bt_impl=board;
        sig_state.signals=signal_model;
        if (caches) {
            cache_state.cache_effects=caches->effects;
            spd_state.headers_checked=fenced;
            for (auto& [site,e]:cache_state.cache_effects)
                if (variant && variant->selected.count(field_id(e.declaration))) e.strong=false;
        }
        if (smt) {
            scalars = smt->inputs();
            for (const auto& [id,value] : scalars) scalar_cells.insert(id);
        }
    }
    void finish_expression() { call_results.clear(); temporary_owners.clear(); }
    void completed(unsigned line) {
        if (variant) for (auto& rule:variant->rules)
            if ((rule.kind=="event_any" && rule.values.count(line)) ||
                (rule.kind=="return_after" && rule.line==line)) events.insert(line);
    }
    void necessary_access(unsigned line,const Diagnostics& diagnostics) const;
    void verify_exit(unsigned line);
    void induction(Cursor var, long long n) {
        if (smt) {
            auto term = scalar_value(clang_Cursor_getVarDeclInitializer(var));
            scalar_store(slot_id(var),term + term.ctx().bv_val(static_cast<int64_t>(n),32));
        }
    }

    Predicate predicate(Cursor expr);

    bool assume(const Predicate& test, bool truth) {
        if (!test.parameter) return test.flipped == truth;
        bool required = truth != test.flipped;
        auto [it, inserted] = guards.emplace(*test.parameter, required);
        guard_names.emplace(*test.parameter, test.name);
        return inserted || it->second == required;
    }

    bool total_scalar_guard(Cursor guard) const {
        if (!smt) return false;
        auto formula=smt->translate(guard,scalars,call_results);
        return formula && formula->value.is_bool() && formula->checks.empty();
    }
    std::vector<PathState> constrain(Cursor expr, bool truth, size_t& queries, Clock::time_point deadline) const;

    // Canonicalize every borrowed caller variable to the first formal that
    // names it. Recursive activations can thus reuse declaration identities.
    struct Writebacks {
        std::map<unsigned,unsigned> owners, scalars; // callee cell -> caller cell
        std::set<unsigned> receivers, functions, sequences;
    };
    bool bind_sequence_element(Cursor,size_t);
    Cursor pending_callback(Cursor,bool&,unsigned&) const;
    void advance_dispatch(bool more,unsigned serial) {
        if (!dispatch_after) dispatch_limit=next_subscription;
        dispatch_after=more ? serial : 0;
    }
    PathState enter_callback(Cursor,Writebacks&) const;
    PathState enter(Cursor call, Cursor fn, Writebacks& writebacks);

    void apply_exit(const PathState& output, const Writebacks& writes, Cursor call);

    void drop(unsigned id);

    void opaque_call(Cursor call);

    void transfer_return(Cursor stmt);

    void statement(Cursor stmt);
    // Remove zero-owner objects, then release their outgoing fields in turn.
    // Unreachable cycles keep their incoming edges, exactly as in reference counting.
    void release();

    using CleanupPair=std::pair<OwnerGroup,OwnerGroup>;
    std::optional<unsigned> cleanup_sample;
    std::optional<CleanupPair> cleanup_targets(const BlackboardCleanup& site,Cursor reset) const;

    // Project only after ruling out every root and incoming edge from outside the pair.
    // This keeps an unrelated live object or SCC out of the inferred obligation.
    std::optional<PathState> isolated_cleanup_pair(const CleanupPair& pair) const;
    std::set<std::string> cache_holders, protocol_obligations;
    void verify_spdlog_exit(unsigned line) const;
    std::optional<std::pair<unsigned,size_t>> board_observer;
    std::string board_observation() const;
    void verify_board_observation(unsigned line) const;
    std::string protocol_result(unsigned exit_line);
    size_t live_count() const { return graph.size(); }
    std::string lifetime_snapshot(unsigned line) const {
        std::vector<size_t> live,released;
        for (const auto& group : allocated) (graph.count(group) ? live : released).push_back(group.instance);
        std::sort(live.begin(),live.end());
        std::sort(released.begin(),released.end());
        using namespace json_output;
        return obj({{"line",number(line)},{"live_instances",numbers(live)},{"released_instances",numbers(released)}});
    }

    std::string input_model() const {
        std::map<std::string,std::string> model;
        if (smt) model=smt_path.witness;
        else {
            for (int i=0;i<clang_Cursor_getNumArguments(entry_function);++i) {
                auto p=clang_Cursor_getArgument(entry_function,i);
                auto t=integer_type(p);
                if (t && !name(p).empty()) model[name(p)]=t->boolean()?"false":"0";
            }
            for (auto [id,value]:guards) model[guard_names.at(id)]=value?"true":"false";
            for (const auto& [id,domain]:integer_inputs) model[domain.name]=std::to_string(domain.ranges.front().first);
        }
        return json_output::obj({model.begin(),model.end()});
    }
    void report(const std::string& event,unsigned line, std::map<std::string, std::string>& witnesses,
                Diagnostics& diagnostics,RecoveryChecks& checks,JointRepair* repair,bool structural) const;
};
