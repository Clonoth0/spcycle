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
public:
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
                return OwnerGroup{position(expr), context};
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
    std::set<OwnerGroup> lock_temporaries;
    bool strengthened(const Location& slot) const {
        return variant && slot.owner && spdlog_protocol && clang_equalCursors(slot.field,message_worker) &&
               pointer_kind(slot.field)=="weak_ptr" && variant->selected.count(field_id(slot.field));
    }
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
    bool update_scalar(Cursor c) {
        auto parts = children(c);
        if (parts.empty() || !integer_type(c)) return false;
        auto op = clang_getCursorBinaryOperatorKind(c);
        auto unary = clang_getCursorUnaryOperatorKind(c);
        bool inc = unary == CXUnaryOperator_PreInc || unary == CXUnaryOperator_PostInc;
        bool dec = unary == CXUnaryOperator_PreDec || unary == CXUnaryOperator_PostDec;
        if (!inc && !dec && op != CXBinaryOperator_Assign && c.kind != CXCursor_CompoundAssignOperator) return false;
        auto lhs = expression_call(parts.front());
        auto decl = clang_getCursorReferenced(lhs);
        auto id = position(decl);
        bool indirect=clang_getCursorUnaryOperatorKind(lhs)==CXUnaryOperator_Deref;
        if(indirect) {
            auto member=expression_call(children(lhs).at(0));
            if(member.kind!=CXCursor_MemberRefExpr) throw std::runtime_error("unsupported indirect scalar store");
            id=borrowed_cell(location(member,locals),c);
        } else if (lhs.kind != CXCursor_DeclRefExpr || !scalar_cells.count(id))
            throw std::runtime_error("unsupported integer assignment target on line " + std::to_string(position(c,true)));
        if (op == CXBinaryOperator_Assign) {
            scalar_store(id,assigned_value(parts.at(1)));
            return true;
        }
        auto type = *integer_type(lhs);
        // The supported Clang targets use a 32-bit int. Small integers promote to int.
        IntegerType left = type.bits < 32 ? IntegerType{32,true} : type;
        auto right = inc || dec ? IntegerType{32,true} : integer_type(parts.at(1)).value_or(IntegerType{0,false});
        if (!right.bits || type.boolean()) throw std::runtime_error("unsupported scalar update");
        IntegerType promoted = right.bits < 32 ? IntegerType{32,true} : right;
        bool shift = op == CXBinaryOperator_ShlAssign || op == CXBinaryOperator_ShrAssign;
        auto common = left;
        if (!shift) {
            if (promoted.bits > left.bits) common = promoted;
            if (promoted.bits == left.bits) common.is_signed = left.is_signed && promoted.is_signed;
        }
        auto a = convert_integer(indirect?scalars.at(id):scalar_value(lhs),type,common);
        auto b = inc || dec ? a.ctx().bv_val(1,32) : scalar_value(parts.at(1));
        auto rhs_type = shift ? promoted : common;
        b = convert_integer(b,right,rhs_type);
        if (inc) op = CXBinaryOperator_Add;
        else if (dec) op = CXBinaryOperator_Sub;
        else {
            switch (op) {
            case CXBinaryOperator_AddAssign: op=CXBinaryOperator_Add; break;
            case CXBinaryOperator_SubAssign: op=CXBinaryOperator_Sub; break;
            case CXBinaryOperator_MulAssign: op=CXBinaryOperator_Mul; break;
            case CXBinaryOperator_DivAssign: op=CXBinaryOperator_Div; break;
            case CXBinaryOperator_RemAssign: op=CXBinaryOperator_Rem; break;
            case CXBinaryOperator_ShlAssign: op=CXBinaryOperator_Shl; break;
            case CXBinaryOperator_ShrAssign: op=CXBinaryOperator_Shr; break;
            case CXBinaryOperator_AndAssign: op=CXBinaryOperator_And; break;
            case CXBinaryOperator_OrAssign: op=CXBinaryOperator_Or; break;
            case CXBinaryOperator_XorAssign: op=CXBinaryOperator_Xor; break;
            default: throw std::runtime_error("unsupported compound assignment");
            }
        }
        auto value = binary_integer(op,{a,{}},{b,{}},common,rhs_type,position(c,true));
        scalar_store(id,convert_integer(checked(*value),common,type));
        return true;
    }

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
    Value read(Location slot) {
        if (!slot.owner) {
            if (auto w=weak_handles.find(slot.local);w!=weak_handles.end()) return w->second;
            if (auto it=static_owners.find(slot.local); it!=static_owners.end()) return it->second;
            return locals.at(slot.local);
        }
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
        lock_temporaries.insert(*value.group);
        return value;
    }
    void write(Location slot, Value rhs, Cursor source) {
        if (!slot.owner) {
            if (auto w=weak_handles.find(slot.local);w!=weak_handles.end()) w->second=rhs;
            else if (auto it=static_owners.find(slot.local); it!=static_owners.end()) it->second=rhs;
            else locals.at(slot.local)=rhs;
            return;
        }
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
    // Synthetic slots distinguish the same field on independent local records.
    std::map<unsigned,std::map<std::string,unsigned>> member_sequences;
    unsigned next_member=~0u;
    unsigned sequence_source(Cursor) const;
    unsigned container_receiver(Cursor) const;
    ContainerSlots* local_container(Cursor);
    Value* element_slot(Cursor);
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
    OwnerGroup board_receiver(Cursor call) {
        auto base=expression_call(method_base(call));
        if (std_call(base,"operator->")) return subobject(base,locals).allocation;
        auto board=read(location(base,locals));
        return live_address(board,call).allocation;
    }
    OwnerGroup key_owner(Cursor call, std::string& key) {
        OwnerGroup obj=board_receiver(call);
        if (key.empty() || key.front()!='@' || bt_method(call,"Blackboard","unset")) return obj;
        key.erase(0,1);
        std::set<OwnerGroup> seen;
        while (parents.count(obj) && parents.at(obj).group && graph.count(*parents.at(obj).group)) {
            if (!seen.insert(obj).second) throw std::runtime_error("cyclic Blackboard parent navigation");
            obj=*parents.at(obj).group;
        }
        return obj;
    }
    Value board_get(Cursor call, bool output=false) {
        auto key=board_key(call);
        auto board=key_owner(call,key);
        auto& fields=graph.at(board);
        auto it=fields.find("key:"+key);
        if (it==fields.end()) {
            if (!output) throw NoNormalReturn{};
            return {};
        }
        const auto type=clang_getCanonicalType(output ? clang_getCursorType(clang_Cursor_getArgument(call,1))
                                                      : clang_getCursorType(call));
        if (key_types[board][key]!=str(clang_getTypeSpelling(type)))
            throw std::runtime_error("Blackboard get type mismatch for "+key);
        Value result=field_values[board]["key:"+key];
        if (output) write(location(clang_Cursor_getArgument(call,1),locals),result,call);
        return result;
    }
    void board_store(Cursor call) {
        auto key=board_key(call);
        auto board=key_owner(call,key);
        auto& fields=graph.at(board);
        if (bt_method(call,"Blackboard","unset")) {
            if (bt_impl) board_entries[board].erase(key);
            fields.erase("key:"+key);
            field_values[board].erase("key:"+key);
            key_types[board].erase(key);
            return;
        }
        auto arg=clang_Cursor_getArgument(call,1);
        auto type=clang_getCanonicalType(clang_getCursorType(arg));
        auto spelling=str(clang_getTypeSpelling(type));
        if (clang_isConstQualifiedType(type) && spelling.find("const ")==0) spelling.erase(0,6);
        auto& stored=key_types[board][key];
        if (!stored.empty() && stored!=spelling)
            throw std::runtime_error("Blackboard set changes key type for "+key);
        stored=spelling;
        Value target;
        if (pointer_kind(arg)=="shared_ptr") target=eval(arg,locals,context);
        else if (!passive(arg)) throw std::runtime_error("unsupported Blackboard payload");
        if (bt_impl) {
            store_entry(call,board,key,target);
            field_values[board]["key:"+key]=target;
            return;
        }
        auto& edges=fields["key:"+key];
        edges.clear();
        field_values[board]["key:"+key]=target;
        if (target.group) edges.push_back({*target.group,"["+key+"]",position(call,true),call_lines,
                                     clang_getNullCursor(),clang_getCursorLocation(call),target.stored});
    }

    // These expressions only observe scalar state. Do not treat arbitrary calls
    // nested inside a comparison or an ostream insertion as harmless.
    bool observation(Cursor c) {
        if (passive(c)) return true;
        if (bt_method(c,"Blackboard","get") && pointer_kind(c)!="shared_ptr") {
            auto key=board_key(c);
            auto owner=key_owner(c,key);
            bool output=clang_Cursor_getNumArguments(c)==2;
            if (output && pointer_kind(clang_Cursor_getArgument(c,1))=="shared_ptr") board_get(c,true);
            else if (!output && !key_types[owner].count(key) && escaped.empty())
                throw NoNormalReturn{};
            // An opaque tick can generate scalar entries. Such observations
            // carry no owner and remain covered by the opaque-call diagnostic.
            return true;
        }
        if (bt_method(c,"Blackboard","rootBlackboard")) { board_receiver(c); return true; }
        if (c.kind==CXCursor_CallExpr && in_std(clang_getCursorReferenced(c)) &&
            (name(c)=="expired" || name(c)=="get") && clang_Cursor_getNumArguments(c)==0)
            return true;
        if (c.kind==CXCursor_UnexposedExpr || c.kind==CXCursor_ParenExpr ||
            (c.kind==CXCursor_UnaryOperator && clang_getCursorUnaryOperatorKind(c)==CXUnaryOperator_LNot) ||
            (c.kind==CXCursor_BinaryOperator && clang_getCursorBinaryOperatorKind(c)==CXBinaryOperator_EQ)) {
            auto parts=children(c);
            return !parts.empty() && std::all_of(parts.begin(),parts.end(),[&](Cursor p){return observation(p);});
        }
        return false;
    }

    Value tree_value(Cursor expr) {
        Cursor call=expression_call(expr);
        auto decl=clang_getCursorReferenced(call);
        if (bt_method(call,"BehaviorTreeFactory","createTree")) {
            auto arg=clang_Cursor_getArgument(call,1);
            if (!(arg.kind==CXCursor_UnexposedExpr && children(arg).empty()))
                return eval(arg,locals,context);
            // libclang represents the omitted argument by an empty placeholder.
            auto parts=children(clang_Cursor_getArgument(decl,1));
            if (parts.empty() || !bt_method(expression_call(parts.back()),"Blackboard","create"))
                throw std::runtime_error("unknown createTree default board");
            OwnerGroup obj{position(call),context};
            return allocate(obj);
        }
        if (decl.kind==CXCursor_Constructor && call.kind==CXCursor_CallExpr) {
            int count=clang_Cursor_getNumArguments(call);
            if (!count) return {};
            if (count==1) call=expression_call(clang_Cursor_getArgument(call,0));
        }
        if (name(call)=="move" && in_std(clang_getCursorReferenced(call))) {
            auto var=clang_getCursorReferenced(expression_call(clang_Cursor_getArgument(call,0)));
            unsigned id=position(var);
            if (trees.count(id)) {
                auto root=locals.at(id);
                locals.at(id)={};
                return root;
            }
        }
        throw std::runtime_error("unsupported Tree ownership transfer on line "+std::to_string(position(expr,true)));
    }

#include "spdlog_transfers.inc"
#include "signals2_transfers.inc"
#include "blackboard_transfers.inc"

    Value construct_owner(Cursor call,const Slots& bindings,const Context& ctx) {
        if (spdlog_protocol) {
            auto modeled=spdlog_allocation(call,bindings,ctx);
            if (modeled) return *modeled;
        }
        auto product=allocated_type(call);
        if (qualified_decl(record_for(product))=="std::atomic" && clang_Cursor_getNumArguments(call)==1 &&
            integer_type(clang_Type_getTemplateArgumentAsType(product,0)) && integer_type(clang_Cursor_getArgument(call,0)) &&
            passive(clang_Cursor_getArgument(call,0))) return allocate({position(call),ctx});
        auto plan=constructor_plan(call);
        int count=clang_Cursor_getNumArguments(plan.ctor), argc=clang_Cursor_getNumArguments(call);
        std::vector<Value> values(count);
        std::vector<std::string> kinds(count);
        for (int i=0;i<count;++i) {
            auto param=clang_Cursor_getArgument(plan.ctor,i);
            auto type=clang_getCanonicalType(clang_getCursorType(param));
            auto arg=i<argc ? clang_Cursor_getArgument(call,i) : default_argument(param);
            kinds[i]=pointer_kind(value_type(type));
            if (kinds[i]=="shared_ptr" || kinds[i]=="weak_ptr") {
                auto actual=expression_call(arg);
                bool moved=std_call(actual,"move");
                if (moved) actual=expression_call(clang_Cursor_getArgument(actual,0));
                // Ownership-affecting argument evaluations must have an unambiguous order.
                if ((moved && argc!=1) || (actual.kind!=CXCursor_DeclRefExpr && actual.kind!=CXCursor_CXXNullPtrLiteralExpr) ||
                    type.kind==CXType_RValueReference) throw std::runtime_error("unsupported constructor ownership argument");
                if (actual.kind!=CXCursor_CXXNullPtrLiteralExpr) {
                    auto from=pointer_kind(actual);
                    if ((from!="shared_ptr" && from!="weak_ptr") || (from=="weak_ptr" && kinds[i]=="shared_ptr") ||
                        !clang_equalTypes(clang_Type_getTemplateArgumentAsType(value_type(type),0),
                                          clang_Type_getTemplateArgumentAsType(clang_getCanonicalType(clang_getCursorType(actual)),0)))
                        throw std::runtime_error("unsupported constructor pointer conversion");
                }
                values[i]=eval(actual,bindings,ctx);
                if (moved && type.kind!=CXType_LValueReference && kinds[i]==pointer_kind(actual) &&
                    !clang_isConstQualifiedType(clang_getCanonicalType(clang_getCursorType(actual))))
                    write(location(actual,bindings),{},arg);
            } else {
                bool stream=qualified_decl(record_for(allocated_type(call)))=="spdlog::sinks::ostream_sink" &&
                    pointer_kind(value_type(type))=="basic_ostream" &&
                    (pointer_kind(arg)=="basic_ostringstream" || pointer_kind(arg)=="basic_ostream");
                if (!passive(arg) || (!stream && (!integer_type(value_type(type)) || !integer_type(arg))))
                    throw std::runtime_error("unsupported constructor scalar or reference argument");
            }
        }
        auto obj=allocate({position(call),ctx});
        for (const auto& init:plan.initializers) {
            auto kind=pointer_kind(init.field);
            if (kind!="shared_ptr" && kind!="weak_ptr") continue;
            int i=init.parameter;
            if ((kinds[i]!="shared_ptr" && kinds[i]!="weak_ptr") || (kinds[i]=="weak_ptr" && kind=="shared_ptr"))
                throw std::runtime_error("unsupported constructor member conversion");
            auto formal=clang_Cursor_getArgument(plan.ctor,i);
            auto formal_type=value_type(clang_getCursorType(formal));
            auto member_type=clang_getCanonicalType(clang_getCursorType(init.field));
            if (member_type.kind==CXType_LValueReference ||
                !preserves_address(clang_Type_getTemplateArgumentAsType(formal_type,0),
                                   clang_Type_getTemplateArgumentAsType(member_type,0)))
                throw std::runtime_error("unsupported constructor member pointer conversion");
            write({0,obj,init.field},values[i],init.field);
            if (init.move && kind==kinds[i]) {
                auto param=clang_Cursor_getArgument(plan.ctor,i);
                auto type=clang_getCanonicalType(clang_getCursorType(param));
                if (clang_isConstQualifiedType(formal_type)) continue;
                if (type.kind!=CXType_LValueReference) values[i]={};
                else
                    throw std::runtime_error("unsupported move from reference parameter");
            }
        }
        for (const auto& init:plan.initializers) {
            auto formal=clang_Cursor_getArgument(plan.ctor,init.parameter);
            bool supplied=init.parameter<argc;
            auto arg=supplied ? clang_Cursor_getArgument(call,init.parameter) : default_argument(formal);
            auto f=init.field;
            auto kind=pointer_kind(f);
            std::string effect=kind=="shared_ptr"?"strong":kind=="weak_ptr"?"weak":
                clang_getCanonicalType(clang_getCursorType(f)).kind==CXType_LValueReference?"borrowed_reference":"scalar";
            factories->constructor_evidence.insert(constructor_binding_record(call,f,formal,arg,supplied,effect));
        }
        return obj;
    }

    static std::string constructor_binding_record(Cursor call,Cursor field,Cursor formal,Cursor arg,bool supplied,const std::string& effect) {
        using namespace json_output;
        return obj({{"allocation",Diagnostics::location(clang_getCursorLocation(call))},
                    {"field",quote(name(field))},{"declaration",Diagnostics::location(clang_getCursorLocation(field))},
                    {"parameter",quote(name(formal))},{"argument",Diagnostics::location(clang_getCursorLocation(arg))},
                    {"default_argument",supplied?"false":"true"},{"effect",quote(effect)}});
    }

    Value eval(Cursor expr, const Slots& locals, std::vector<unsigned> context) {
        auto parts = children(expr);
        if (expr.kind == CXCursor_CXXNullPtrLiteralExpr) return {};
        if (expr.kind == CXCursor_MemberRefExpr && (pointer_kind(expr)=="shared_ptr" || pointer_kind(expr)=="weak_ptr")) {
            return load_owner(location(expr, locals),expr);
        }
        if (expr.kind == CXCursor_DeclRefExpr) {
            unsigned id = position(clang_getCursorReferenced(expr));
            if (locals.count(id) || static_owners.count(id) || references.count(id) || weak_handles.count(id)) return read(local_slot(id));
        }
        if (expr.kind == CXCursor_CallExpr) {
            if (auto slot=element_slot(expr)) return *slot;
            auto callee = clang_getCursorReferenced(expr);
            auto temporary=elided_handle_value(expr);
            if (!clang_Cursor_isNull(temporary)) return eval(temporary,locals,context);
            if (bt_impl && bt_method(expr,"Blackboard","parent")) return navigate_parent(expr);
            if (bt_impl && bt_method(expr,"Blackboard","getEntry")) return lookup_entry(expr);
            if (bt_method(expr,"Tree","rootBlackboard")) return read(location(receiver(expr),locals));
            if (bt_method(expr,"Blackboard","get") && pointer_kind(expr)=="shared_ptr") return board_get(expr);
            if (name(callee)=="lock" && in_std(callee)) return lock_weak(expr);
            if (std_call(expr,"move")) return eval(clang_Cursor_getArgument(expr,0),locals,context);
            if (callee.kind == CXCursor_Constructor && (pointer_kind(expr)=="shared_ptr" || pointer_kind(expr)=="weak_ptr")) {
                int argc = clang_Cursor_getNumArguments(expr);
                if (argc == 0) return {};
                if (argc == 1) {
                    auto arg=clang_Cursor_getArgument(expr,0);
                    if (pointer_kind(expr)=="shared_ptr" && pointer_kind(arg)=="weak_ptr")
                        throw std::runtime_error("throwing weak_ptr promotion is unsupported");
                    if (pointer_kind(expr)=="weak_ptr" && pointer_kind(arg)=="shared_ptr")
                        return eval(arg,locals,context);
                    if (pointer_kind(arg)=="shared_ptr" || pointer_kind(arg)=="weak_ptr") {
                        auto element=[](Cursor c) {return clang_Type_getTemplateArgumentAsType(clang_getCanonicalType(clang_getCursorType(c)),0);};
                        if (!preserves_address(element(arg),element(expr))) unsupported_alias(expr);
                    }
                    return consume(arg,callee,locals);
                }
                if (argc==2 && pointer_kind(expr)=="shared_ptr") {
                    auto owner=clang_Cursor_getArgument(expr,0);
                    if (pointer_kind(owner)!="shared_ptr") unsupported_alias(expr);
                    auto address=raw_pointer(clang_Cursor_getArgument(expr,1),locals);
                    return {eval(owner,locals,context).group,address}; // C++17 alias constructor copies its owner
                }
            }
            if (name(callee) == "make_shared" && in_std(callee)) {
                if (clang_Cursor_getNumArguments(expr)>0) {
                    try { return construct_owner(expr,locals,context); }
                    catch (const PathLimit&) { throw; }
                    catch (const EmptyOwner&) { throw; }
                    catch (const std::runtime_error& e) {
                        throw std::runtime_error("make_shared "+qualified_decl(record_for(allocated_type(expr)))+
                            " on line "+std::to_string(position(expr,true))+": "+e.what());
                    }
                }
                OwnerGroup obj{position(expr), context};
                return allocate(obj);
            }
            if (callee.kind==CXCursor_CXXMethod && clang_CXXMethod_isStatic(callee) &&
                pointer_kind(expr)=="shared_ptr") {
                auto fn=clang_getCursorDefinition(callee);
                const auto& summary=factories->static_summary(fn);
                std::vector<Value> args;
                for (int i=0;i<clang_Cursor_getNumArguments(expr);++i) {
                    auto arg=clang_Cursor_getArgument(expr,i);
                    if (arg.kind==CXCursor_UnexposedExpr && children(arg).empty()) {
                        auto param=children(clang_Cursor_getArgument(fn,i));
                        if (param.empty() || !clang_isExpression(param.back().kind))
                            throw std::runtime_error("missing static factory default argument");
                        arg=param.back();
                    }
                    args.push_back(eval(arg,locals,context));
                }
                auto site=clang_getCursorLocation(summary.allocation);
                CXFile file;
                clang_getExpansionLocation(site,&file,nullptr,nullptr,nullptr);
                OwnerGroup obj{position(summary.allocation),calls->push(context,expr),
                           clang_Location_isFromMainFile(site) ? "" : str(clang_getFileName(file))};
                if (clang_Location_isFromMainFile(clang_getCursorLocation(expr))) obj.factory_call=position(expr);
                obj=allocate(obj);
                for (const auto& binding : summary.fields) {
                    write({0,obj,binding.field},args.at(binding.formal),binding.initializer);
                    if (bt_method(expr,"Blackboard","create") && name(binding.field)=="parent_bb_")
                        parents[obj]=args.at(binding.formal);
                }
                return obj;
            }
            if (callee.kind == CXCursor_FunctionDecl && clang_Cursor_getNumArguments(expr) == 0) {
                auto obj = factories->resolve(expr, context, *calls);
                if (obj) return allocate(*obj);
                return {};
            }
        }
        if (expr.kind==CXCursor_CXXFunctionalCastExpr && !parts.empty())
            return eval(parts.back(),locals,context);
        if ((expr.kind == CXCursor_UnexposedExpr || expr.kind == CXCursor_ParenExpr) &&
            parts.size() == 1) return eval(parts[0], locals, context);
        throw std::runtime_error("unsupported pointer expression on line " + std::to_string(position(expr,true)));
    }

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
    StoredAddress subobject(Cursor expr,const Slots& bindings) {
        expr=address_operand(expr);
        auto parts=children(expr);
        if (expr.kind==CXCursor_DeclRefExpr && raw_addresses.count(position(clang_getCursorReferenced(expr))))
            return live_address({{},raw_pointer(expr,bindings)},expr);
        if (std_call(expr,"operator->") || std_call(expr,"operator*")) {
            if (clang_Cursor_getNumArguments(expr)!=1) unsupported_alias(expr);
            return live_address(eval(clang_Cursor_getArgument(expr,0),bindings,context),expr);
        }
        if (expr.kind==CXCursor_MemberRefExpr && parts.size()==1) {
            auto field=clang_getCursorReferenced(expr);
            auto parent=clang_getCursorSemanticParent(field);
            if (field.kind!=CXCursor_FieldDecl || parent.kind==CXCursor_UnionDecl ||
                clang_Cursor_isBitField(field)) unsupported_alias(expr);
            auto offset=clang_Cursor_getOffsetOfField(field);
            if (offset<0 || offset%8!=0) unsupported_alias(expr);
            auto address=subobject(parts.front(),bindings);
            address.offset+=offset/8;
            address.path.push_back(field_id(field));
            return address;
        }
        unsupported_alias(expr);
    }
    static bool preserves_address(CXType from,CXType to) {
        from=clang_getUnqualifiedType(clang_getCanonicalType(from));
        to=clang_getUnqualifiedType(clang_getCanonicalType(to));
        return to.kind==CXType_Void || clang_equalTypes(from,to);
    }
    std::optional<StoredAddress> raw_pointer(Cursor expr,const Slots& bindings) {
        expr=address_operand(expr);
        if (bt_impl && bt_method(expr,"Blackboard","rootBlackboard")) return navigate_root(expr);
        if (expr.kind==CXCursor_DeclRefExpr) {
            auto it=raw_addresses.find(position(clang_getCursorReferenced(expr)));
            if (it!=raw_addresses.end()) return it->second;
        }
        if (expr.kind==CXCursor_CXXNullPtrLiteralExpr) return {};
        if (std_call(expr,"get") && pointer_kind(expression_call(method_base(expr)))=="shared_ptr")
            return eval(method_base(expr),bindings,context).stored;
        if (clang_getCursorUnaryOperatorKind(expr)==CXUnaryOperator_AddrOf)
            return subobject(children(expr).at(0),bindings);
        unsupported_alias(expr);
    }
    Location location(Cursor expr, const Slots& bindings) {
        expr=expression_call(expr);
        auto decl=clang_getCursorReferenced(expr);
        if (expr.kind==CXCursor_DeclRefExpr) {
            auto id=position(decl);
            if (bindings.count(id) || static_owners.count(id) || references.count(id) || weak_handles.count(id)) return local_slot(id);
        }
        auto parts=children(expr);
        if (expr.kind==CXCursor_MemberRefExpr && parts.size()==1) {
            if (decl.kind!=CXCursor_FieldDecl) return location(parts.front(),bindings);
            auto base=subobject(parts.front(),bindings);
            return {0,base.allocation,decl,base.path};
        }
        throw std::runtime_error("unsupported smart pointer slot on line "+std::to_string(position(expr,true)));
    }
    Value consume(Cursor arg,Cursor callee,const Slots& bindings) {
        auto formal=clang_Cursor_getArgument(callee,0);
        bool transfers=clang_getCanonicalType(clang_getCursorType(formal)).kind==CXType_RValueReference;
        auto moved=expression_call(arg);
        if (transfers && std_call(moved,"move") && clang_Cursor_getNumArguments(moved)==1) {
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
        if (expr.kind==CXCursor_DeclRefExpr && (containers.count(position(clang_getCursorReferenced(expr))) ||
            member_sequences.count(position(clang_getCursorReferenced(expr))))) return true;
        for (auto child:children(expr)) if (mentions_container(child)) return true;
        return false;
    }
    bool mentions_owner(Cursor expr) const {
        if (pointer_kind(expr)=="shared_ptr") return true;
        if (expr.kind==CXCursor_DeclRefExpr) {
            auto id=position(clang_getCursorReferenced(expr));
            if (containers.count(id) || member_sequences.count(id) || (locals.count(id) && !trees.count(id)) || static_owners.count(id) || references.count(id)) return true;
        }
        for (auto child : children(expr)) if (mentions_owner(child)) return true;
        return false;
    }

    // An unrelated library expression may hide ownership in an aggregate.
    // Record the loss of coverage even when no tracked handle is an operand.
    void escape_tree_operands(Cursor expr, unsigned site) {
        if (expr.kind==CXCursor_DeclRefExpr) {
            unsigned id=position(clang_getCursorReferenced(expr));
            if (trees.count(id) && locals.at(id).group) escaped[site].insert(*locals.at(id).group);
        }
        for (auto part : children(expr)) escape_tree_operands(part,site);
    }

    bool opaque_nonowner_expression(Cursor expr) {
        auto call=expr;
        while (call.kind==CXCursor_UnexposedExpr || call.kind==CXCursor_ParenExpr) {
            auto parts=children(call);
            if (parts.size()!=1) return false;
            call=parts.front();
        }
        if (call.kind!=CXCursor_CallExpr || mentions_owner(expr)) return false;
        escaped.try_emplace(position(call));
        escape_tree_operands(call,position(call));
        return true;
    }
    void bind_owner(unsigned id, CXType type, Cursor arg) {
        bool ref = type.kind == CXType_LValueReference;
        auto value_type = ref ? clang_getPointeeType(type) : type;
        if (pointer_kind(value_type) != "shared_ptr")
            throw std::runtime_error("expected a shared_ptr binding");
        auto actual = arg;
        while (actual.kind == CXCursor_UnexposedExpr || actual.kind == CXCursor_ParenExpr) {
            auto parts = children(actual);
            if (parts.size() != 1) break;
            actual = parts.front();
        }
        if (ref && (actual.kind == CXCursor_DeclRefExpr || actual.kind == CXCursor_MemberRefExpr)) {
            auto slot=location(actual,locals);
            if (!weakened(slot)) references.emplace(id,slot);
            else if (clang_isConstQualifiedType(value_type)) locals.emplace(id,load_owner(slot,actual));
            else throw std::runtime_error("mutable reference to rewritten field");
        }
        else if (!ref || clang_isConstQualifiedType(value_type))
            locals.emplace(id, eval(arg, locals, context));
        else throw std::runtime_error("unsupported mutable reference argument");
    }

public:
    PathState(CallBounds& bounds, FactorySummaries& cache, Cursor entry, SmtSolver* solver, Clock::time_point deadline,VariantCheck* verification,bool fenced=false,const BlackboardImplementation* board=nullptr,const CacheModel* caches=nullptr,const signals2_model::Model* signal_model=nullptr,const LibrarySummaries* library=nullptr)
        : variant(verification), smt(solver), smt_path(solver ? solver->initial() : SmtPath{}), entry_deadline(deadline), calls(&bounds), entry_function(entry), factories(&cache) {
        summaries=library;
        spdlog_protocol=fenced;
        bt_impl=board;
        signals=signal_model;
        if (caches) {
            cache_effects=caches->effects;
            headers_checked=fenced;
            for (auto& [site,e]:cache_effects)
                if (variant && variant->selected.count(field_id(e.declaration))) e.strong=false;
        }
        if (smt) {
            scalars = smt->inputs();
            for (const auto& [id,value] : scalars) scalar_cells.insert(id);
        }
    }
    void finish_expression() { call_results.clear(); lock_temporaries.clear(); }
    void completed(unsigned line) {
        if (variant) for (auto& rule:variant->rules)
            if ((rule.kind=="event_any" && rule.values.count(line)) ||
                (rule.kind=="return_after" && rule.line==line)) events.insert(line);
    }
    void necessary_access(unsigned line,const Diagnostics& diagnostics) const {
        if (!variant) return;
        for (const auto& rule:variant->rules) if (rule.kind=="live_before" && rule.line==line) {
            bool found=false;
            for (auto& group:allocated) {
                unsigned alloc_line;
                clang_getExpansionLocation(diagnostics.allocation_location(group),nullptr,&alloc_line,nullptr,nullptr);
                if (!group.allocation_file.empty() || alloc_line!=rule.allocation) continue;
                found=true;
                if (!graph.count(group)) variant->fail(rule.kind,rule.id,line,input_model(),
                    "instance "+std::to_string(group.instance)+" released before required access");
            }
            if (!found) variant->fail(rule.kind,rule.id,line,input_model(),"required instance not allocated");
            variant->reached.insert(rule.id);
        }
    }
    void verify_exit(unsigned line) {
        using namespace json_output;
        ++variant->exits;
        variant->paths.insert(obj({{"witness",input_model()},{"events",numbers(events)},{"lifetime",lifetime_snapshot(line)}}));
        for (auto& rule:variant->rules) {
            if (rule.kind=="event_any") {
                bool seen=std::any_of(rule.values.begin(),rule.values.end(),[&](int v){return events.count(v);});
                if (!seen) variant->fail(rule.kind,rule.id,line,input_model(),"required event missing on normal exit");
            } else if (rule.kind=="return_in" || (rule.kind=="return_after" && events.count(rule.line))) {
                variant->reached.insert(rule.id);
                auto t=clang_getCanonicalType(clang_getCursorResultType(entry_function));
                if (!smt || !scalar_return || t.kind!=CXType_Int || clang_Type_getSizeOf(t)!=4)
                    throw std::runtime_error("return_in requires an SMT-mode int32 return");
                auto& value=*scalar_return;
                auto bad=value.ctx().bool_val(true);
                for (auto v:rule.values) bad=bad && value!=value.ctx().bv_val(v,32);
                auto path=smt_path;
                if (smt->check(path,bad,line,entry_deadline))
                    variant->fail(rule.kind,rule.id,line,obj({path.witness.begin(),path.witness.end()}),"return outside allowed set");
            }
        }
    }
    void induction(Cursor var, long long n) {
        if (smt) {
            auto term = scalar_value(clang_Cursor_getVarDeclInitializer(var));
            scalar_store(position(var),term + term.ctx().bv_val(static_cast<int64_t>(n),32));
        }
    }

    Predicate predicate(Cursor expr) {
        auto parts = children(expr);
        if ((expr.kind == CXCursor_ParenExpr || expr.kind == CXCursor_UnexposedExpr) && parts.size() == 1)
            return predicate(parts.front());
        if (bt_impl && name(expr)=="operator bool" && expr.kind==CXCursor_CallExpr) {
            auto base=expression_call(method_base(expr));
            auto it=locked_views.find(position(clang_getCursorReferenced(base)));
            if (it!=locked_views.end()) return {{},{},it->second.has_value()};
        }
        if (std_call(expr,"operator bool") && pointer_kind(expression_call(method_base(expr)))=="shared_ptr")
            return {{},{},eval(method_base(expr),locals,context).stored.has_value()};
        if (std_call(expr,"expired") && pointer_kind(expression_call(method_base(expr)))=="weak_ptr")
            return {{},{},!lock_weak(expr).group};
        if (expr.kind==CXCursor_DeclRefExpr) {
            auto it=bool_snapshots.find(position(clang_getCursorReferenced(expr)));
            if (it!=bool_snapshots.end()) return {{},{},it->second};
        }
        if (expr.kind == CXCursor_UnaryOperator &&
            clang_getCursorUnaryOperatorKind(expr) == CXUnaryOperator_LNot) {
            auto result = predicate(parts.at(0));
            result.flipped = !result.flipped;
            return result;
        }
        if (expr.kind == CXCursor_CXXBoolLiteralExpr) {
            auto result = clang_Cursor_Evaluate(expr);
            if (!result) throw std::runtime_error("cannot evaluate bool literal");
            bool value = clang_EvalResult_getAsInt(result) != 0;
            clang_EvalResult_dispose(result);
            return {{}, {}, value};
        }
        auto param = clang_getCursorReferenced(expr);
        if (expr.kind != CXCursor_DeclRefExpr || param.kind != CXCursor_ParmDecl ||
            clang_getCanonicalType(clang_getCursorType(param)).kind != CXType_Bool)
            throw std::runtime_error("expected a bool parameter or literal on line " +
                                     std::to_string(position(expr,true)));
        auto bound = bool_arguments.find(position(param));
        if (bound != bool_arguments.end()) return bound->second;
        return {position(param), name(param), false};
    }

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
    PathState enter(Cursor call, Cursor fn, Writebacks& writebacks) {
        std::map<unsigned,Closure> callback_args;
        std::map<unsigned,std::deque<Closure>> sequence_args;
        ScalarEnv scalar_args;
        std::map<unsigned,unsigned> scalar_borrowed, aliases;
        Slots weak_arguments;
        Slots arguments;
        std::map<unsigned, Location> refs;
        std::map<unsigned, Predicate> predicates;
        std::map<unsigned, unsigned> borrowed;
        int count = clang_Cursor_getNumArguments(fn);
        if (count != clang_Cursor_getNumArguments(call) || clang_Cursor_isVariadic(fn))
            throw std::runtime_error("expected fixed arity direct call");
        for (int i = 0; i < count; ++i) {
            Cursor arg = clang_Cursor_getArgument(call, i);
            Cursor param = clang_Cursor_getArgument(fn, i);
            unsigned id = position(param);
            auto type = clang_getCanonicalType(clang_getCursorType(param));
            if (smt && integer_type(type)) {
                scalar_args.emplace(id,smt->define(smt_path,id,scalar_value(arg)));
                continue;
            }
            if (type.kind == CXType_Bool) {
                predicates.emplace(id, predicate(arg));
                continue;
            }
            bool ref = type.kind == CXType_LValueReference;
            auto target = ref ? clang_getPointeeType(type) : type;
            if (pointer_kind(target)=="function" || callback_protocol::function_sequence(target)) {
                if (ref && !clang_isConstQualifiedType(target))
                    throw std::runtime_error("mutable callback argument");
                if (pointer_kind(target)=="function") callback_args[id]=make_closure(arg);
                else {
                    auto source=expression_call(arg);
                    if (source.kind==CXCursor_CallExpr && clang_CXXConstructor_isCopyConstructor(clang_getCursorReferenced(source)))
                        source=clang_Cursor_getArgument(source,0);
                    auto seq=callback_sequences.find(sequence_source(source));
                    if (seq==callback_sequences.end()) throw std::runtime_error("unsupported callback sequence argument");
                    sequence_args[id]=seq->second;
                }
                continue;
            }
            if (mentions_callback(arg)) throw std::runtime_error("callback passed to unsupported helper");
            if (smt && ref && integer_type(target)) {
                auto actual=expression_call(arg);
                auto cell=scalar_cell(position(clang_getCursorReferenced(actual)));
                // A conversion may materialize a temporary even for a named operand.
                if (actual.kind==CXCursor_DeclRefExpr && scalar_cells.count(cell) &&
                    clang_getCanonicalType(clang_getCursorType(actual)).kind==clang_getCanonicalType(target).kind) {
                    auto [it,first]=scalar_borrowed.emplace(cell,id);
                    if (first) {
                        scalar_args.emplace(id,smt->define(smt_path,id,scalar_value(actual)));
                        writebacks.scalars.emplace(id,cell);
                    } else {
                        aliases.emplace(id,it->second);
                        scalar_args.emplace(id,scalar_args.at(it->second));
                    }
                } else if (clang_isConstQualifiedType(target)) {
                    scalar_args.emplace(id,smt->define(smt_path,id,scalar_value(arg)));
                } else throw std::runtime_error("unsupported mutable scalar reference");
                continue;
            }
            if (pointer_kind(target)=="weak_ptr") {
                if (ref && !clang_isConstQualifiedType(target)) throw std::runtime_error("mutable weak parameter unsupported");
                auto actual=expression_call(arg);
                if (ref && (actual.kind==CXCursor_MemberRefExpr || actual.kind==CXCursor_DeclRefExpr) &&
                    pointer_kind(actual)=="weak_ptr") {
                    auto slot=location(actual,locals);
                    if (slot.owner) refs.emplace(id,slot);
                    else weak_arguments.emplace(id,read(slot));
                } else weak_arguments.emplace(id,eval(arg,locals,context));
                continue;
            }
            if (pointer_kind(target) != "shared_ptr") {
                if (!passive(arg) || mentions_owner(arg))
                    throw std::runtime_error("unsupported non-owner argument on line "+std::to_string(position(arg,true)));
                continue;
            }
            Cursor actual = arg;
            while (actual.kind == CXCursor_UnexposedExpr || actual.kind == CXCursor_ParenExpr) {
                auto parts = children(actual);
                if (parts.size() != 1) break;
                actual = parts.front();
            }
            if (ref && (actual.kind == CXCursor_DeclRefExpr || actual.kind == CXCursor_MemberRefExpr)) {
                Location slot = location(actual, locals);
                if (weakened(slot)) {
                    if (!clang_isConstQualifiedType(target)) throw std::runtime_error("mutable parameter bound to rewritten field");
                    arguments.emplace(id,load_owner(slot,actual));
                } else if (slot.owner || static_owners.count(slot.local)) refs.emplace(id, slot);
                else {
                    auto [cell, first] = borrowed.emplace(slot.local, id);
                    if (first) {
                        arguments.emplace(id, read(slot));
                        writebacks.owners.emplace(id, slot.local);
                    } else refs.emplace(id, Location{cell->second, {}, clang_getNullCursor()});
                }
            } else {
                if (ref && !clang_isConstQualifiedType(target))
                    throw std::runtime_error("unsupported mutable reference argument");
                // A lock() prvalue initializes a by-value parameter directly in C++17.
                // Resetting that parameter must be able to release the last owner inside
                // the callee. Keep temporaries already belonging to sibling arguments.
                auto previous_temporaries=lock_temporaries;
                arguments.emplace(id, eval(arg, locals, context));
                if (variant && !ref) lock_temporaries=std::move(previous_temporaries);
            }
        }
        PathState result = *this;
        for (const auto& item:containers) item.second.retain(result.outer_roots);
        result.containers.clear();
        callback_roots(result.outer_roots);
        result.callbacks=std::move(callback_args);
        result.callback_slots.clear();
        result.isolate_callback_storage();
        result.range_sources.clear();
        result.outer_roots.insert(lock_temporaries.begin(),lock_temporaries.end());
        result.scalar_aliases=std::move(aliases);
        result.scalars = std::move(scalar_args);
        result.scalar_cells.clear();
        for (const auto& item : result.scalars) result.scalar_cells.insert(item.first);
        result.scalar_return.reset();
        result.returned={};
        result.return_site=0;
        result.finish_expression();
        result.iterations.clear();
        result.raw_addresses.clear();
        result.bool_snapshots.clear();
        result.weak_handles=std::move(weak_arguments);
        result.trees.clear();
        result.locals = std::move(arguments);
        result.references = std::move(refs);
        result.bool_arguments = std::move(predicates);
        result.callback_sequences=std::move(sequence_args);
        auto forward=[&](const Closure& target) {
            for (auto [cell,stamp]:target.borrowed) {
                auto prior=forwarded_cells.find(cell);
                if ((target.origin!=context && (prior==forwarded_cells.end() || prior->second!=target.origin)) ||
                    !generations.count(cell) || generations.at(cell)!=stamp)
                    throw std::runtime_error("dangling callback argument");
                if (borrowed.count(cell) || scalar_borrowed.count(cell) || ((result.scalar_cells.count(cell) || result.locals.count(cell)) && !result.forwarded_cells.count(cell)))
                    throw std::runtime_error("callback argument aliases another parameter");
                if (locals.count(cell)) {
                    result.locals.emplace(cell,locals.at(cell));
                    writebacks.owners[cell]=cell;
                } else if (scalars.count(cell)) {
                    result.scalars.emplace(cell,scalars.at(cell));
                    result.scalar_cells.insert(cell);
                    writebacks.scalars[cell]=cell;
                } else throw std::runtime_error("unsupported callback argument borrow");
                result.forwarded_cells.emplace(cell,target.origin);
            }
        };
        for (const auto& [id,f]:result.callbacks) forward(f);
        for (const auto& [id,seq]:result.callback_sequences) for (const auto& f:seq) forward(f);
        for (const auto& [id, obj] : locals)
            if (obj.group && !borrowed.count(id) && !result.forwarded_cells.count(id))
                result.outer_roots.insert(*obj.group);
        result.context = calls->push(context, call);
        // Diagnostic breadcrumbs are excluded from lattice identity.
        result.call_lines.push_back(position(call,true));
        return result;
    }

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
    std::optional<CleanupPair> cleanup_targets(const BlackboardCleanup& site,Cursor reset) const {
        auto w=weak_handles.find(site.observer);
        auto local=locals.find(position(local_reference(reset)));
        if (w==weak_handles.end() || !w->second.group || local==locals.end() || !local->second.group) return {};
        const auto& parent=*w->second.group;
        auto values=field_values.find(parent);
        if (values==field_values.end()) return {};
        auto keyed=values->second.find("key:"+site.key);
        if (keyed==values->second.end() || !keyed->second.group) return {};
        const auto& child=*keyed->second.group;
        auto reverse=parents.find(child);
        if (reverse==parents.end() || !reverse->second.group || reverse->second.group->instance!=parent.instance ||
            (local->second.group->instance!=parent.instance && local->second.group->instance!=child.instance)) return {};
        return CleanupPair{parent,child};
    }

    // Project only after ruling out every root and incoming edge from outside the pair.
    // This keeps an unrelated live object or SCC out of the inferred obligation.
    std::optional<PathState> isolated_cleanup_pair(const CleanupPair& pair) const {
        std::set<OwnerGroup> group{pair.first,pair.second};
        if (!escaped.empty() || group.size()!=2) return {};
        for (const auto& [slot,v]:locals) if (v.group && group.count(*v.group)) return {};
        for (const auto& [slot,v]:static_owners) if (v.group && group.count(*v.group)) return {};
        for (const auto& g:persistent_roots()) if (group.count(g)) return {};
        if (returned.group && group.count(*returned.group)) return {};
        for (const auto& [from,fields]:graph) if (!group.count(from))
            for (const auto& [key,edges]:fields) for (const auto& edge:edges)
                if (group.count(edge.target)) return {};
        auto focused=*this;
        focused.locals.clear();
        focused.static_owners.clear();
        focused.returned={};
        focused.outer_roots.clear();
        focused.cache_slots.clear();
        focused.allocated=group;
        focused.graph.clear();
        for (const auto& g:group) {
            auto found=graph.find(g);
            if (found==graph.end()) continue;
            auto& fields=focused.graph[g];
            for (const auto& [key,edges]:found->second)
                for (const auto& edge:edges) if (group.count(edge.target)) fields[key].push_back(edge);
        }
        // A surviving pair must be retained by its own strong cycle.
        if (!focused.graph.empty()) {
            OwnershipGraph view(focused.graph);
            if (view.cores.size()!=1 || view.cores.front().size()!=2) return {};
            bool parent_link=false;
            for (const auto& arc:view.arcs)
                if (view.nodes[arc.from].instance==pair.second.instance && view.nodes[arc.to].instance==pair.first.instance &&
                    arc.edge.field=="parent_bb_") parent_link=true;
            if (!parent_link) return {};
        }
        return focused;
    }
    std::set<std::string> cache_holders, protocol_obligations;
    void verify_spdlog_exit(unsigned line) const {
        // The audited probe submits one accepted and one queued message.
        // Its late submission must reach the error handler after pool.reset().
        for (const char* metric:{"pool_expired_at_release","worker_stopped_at_release","accepted",
                 "late","shutdown_errors","queued_logger_alive","queued","released_after_drain",
                 "queued_logger_expired_final","sink_released"}) {
            auto it=protocol_metrics.find(metric);
            auto actual=it==protocol_metrics.end()?0:it->second;
            unsigned expected=std::string(metric)=="late"?0:1;
            if (actual!=expected) variant->fail("spdlog_protocol",metric,line,input_model(),
                "expected "+std::to_string(expected)+", observed "+std::to_string(actual));
        }
    }
    std::optional<std::pair<unsigned,size_t>> board_observer;
    std::string board_observation() const {
        using namespace json_output;
        return obj({{"aliases",array(board_aliases)},{"guard_path",array(cache_decisions)},{"observer_line",number(board_observer?board_observer->first:0)},
                    {"observer_instance",number(board_observer?board_observer->second:0)}});
    }
    void verify_board_observation(unsigned line) const {
        if (board_return!=1 || !board_observer)
            variant->fail("released_at_return","Blackboard",line,input_model(),"required lifetime or business guard failed");
        if (!variant->expected_board_observations.count(board_observation()))
            variant->fail("alias_identity","Blackboard",line,input_model(),"navigation, entry or observed object changed");
    }
    std::string protocol_result(unsigned exit_line) {
        protocol_line=exit_line;
        auto before=live_count();
        for (auto storage:{CacheStorage::ThreadLocal,CacheStorage::Static}) {
            for (auto key:cache_teardown_order(storage,0)) {
                clear_cache(key,storage==CacheStorage::Static?"static_destruction":"main_thread_exit");
                release();
            }
        }
        using namespace json_output;
        if (bt_impl) return obj({{"scope",quote("reviewed_blackboard_release")},{"implementation",quote(bt_impl->file)},
            {"return_value",board_return?std::to_string(*board_return):"null"},{"contracts",array(protocol_checks)},
            {"input",input_model()},{"cache_decisions",array(cache_decisions)},
            {"aliases",array(board_aliases)},{"cache_events",array(cache_events)},{"live_after_entry_locals",number(before)},
            {"live_after_termination",number(live_count())}});
        std::vector<std::pair<std::string,std::string>> metrics;
        for (const char* key:{"pool_expired_at_release","worker_stopped_at_release","accepted","late","shutdown_errors",
                              "queued_logger_alive","queued_delivered","released_after_drain","queued_logger_expired_final","sink_released"}) {
            auto it=protocol_metrics.find(std::string(key)=="queued_delivered" ? "queued" : key);
            metrics.push_back({key,number(it==protocol_metrics.end()?0:it->second)});
        }
        return obj({{"scope",quote("reviewed_single_worker_fifo")},
            {"flush_tail",quote("worker-local flush handle released before caller continues")},
            {"cache_events",array(cache_events)},{"live_after_main_locals",number(before)},{"live_after_termination",number(live_count())},
            {"metrics",obj(metrics)},{"contracts",array(protocol_checks)},{"events",array(protocol_events)}});
    }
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
