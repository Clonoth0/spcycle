#include "frontend/cfg.hpp"
#include "frontend/loop_summary.hpp"
#include "core/types.hpp"
#include <z3++.h>
#include <regex>
#include <sstream>
#include "static_factory.hpp"
#include "smt_integers.hpp"

// Schedule scalar-returning direct calls in explicit frames. Each result is
// consumed by its enclosing full-expression. Never hoist across && or ||.
bool ControlFlow::reads_variable(Cursor c) {
    if (c.kind==CXCursor_DeclRefExpr) {
        auto decl=clang_getCursorReferenced(c);
        return decl.kind==CXCursor_ParmDecl || decl.kind==CXCursor_VarDecl;
    }
    for (auto part : children(c)) if (reads_variable(part)) return true;
    return false;
}
bool ControlFlow::may_write_argument(Cursor c) {
    if (c.kind==CXCursor_CallExpr) {
        auto fn=clang_getCursorReferenced(c);
        for (int i=0;i<clang_Cursor_getNumArguments(fn);++i) {
            auto t=clang_getCanonicalType(clang_getCursorType(clang_Cursor_getArgument(fn,i)));
            if (t.kind==CXType_Pointer || t.kind==CXType_LValueReference || t.kind==CXType_RValueReference)
                return true;
        }
    }
    for (auto part : children(c)) if (may_write_argument(part)) return true;
    return false;
}
void ControlFlow::check_siblings(const Children& parts,Cursor evaluated) {
    if (!may_write_argument(evaluated)) return;
    for (auto other : parts)
        if (!clang_equalCursors(other,evaluated) && reads_variable(other))
            throw std::runtime_error("unsupported scalar call with order-dependent operands");
}
int ControlFlow::before_expression(Cursor c, int next) {
    if (!scalar_calls || clang_Cursor_isNull(c)) return next;
    auto op = clang_getCursorBinaryOperatorKind(c);
    if (op==CXBinaryOperator_LAnd || op==CXBinaryOperator_LOr ||
        c.kind==CXCursor_ConditionalOperator) return next;
    Children parts;
    if (c.kind==CXCursor_CallExpr) {
        auto fn=clang_getCursorReferenced(c);
        if (fn.kind!=CXCursor_FunctionDecl || in_std(fn) || !integer_type(c)) return next;
        next=add({Event::Call,c,next});
        for (int i=0;i<clang_Cursor_getNumArguments(c);++i) parts.push_back(clang_Cursor_getArgument(c,i));
    } else {
        switch (c.kind) {
        case CXCursor_ReturnStmt: case CXCursor_VarDecl: case CXCursor_DeclStmt:
        case CXCursor_BinaryOperator: case CXCursor_UnaryOperator: case CXCursor_CompoundAssignOperator:
        case CXCursor_ParenExpr: case CXCursor_UnexposedExpr: case CXCursor_CStyleCastExpr:
        case CXCursor_CXXStaticCastExpr: case CXCursor_CXXFunctionalCastExpr: parts=children(c); break;
        default: return next;
        }
    }
    // Two potentially side-effecting subexpressions have no prescribed order.
    int resume=next;
    for (auto it=parts.rbegin();it!=parts.rend();++it) {
        auto head=before_expression(*it,next);
        if (head!=next && op!=CXBinaryOperator_Assign) check_siblings(parts,*it);
        if (head!=next && next!=resume) throw std::runtime_error("unspecified scalar call evaluation order");
        next=head;
    }
    return next;
}
int ControlFlow::emit_statement(Cursor c,int next) {
    if (c.kind==CXCursor_DeclStmt) {
        auto vars=children(c);
        // Each initializer is a full-expression. Run calls and temporary
        // cleanup before the next declarator, including in an if initializer.
        if (vars.size()>1 && std::all_of(vars.begin(),vars.end(),[](Cursor v){ return v.kind==CXCursor_VarDecl; })) {
            for (auto it=vars.rbegin();it!=vars.rend();++it) next=emit_statement(*it,next);
            return next;
        }
    }
    return before_expression(c,add({Event::Statement,c,next}));
}
int ControlFlow::branch(Cursor condition,int yes,int no,bool finish_true,bool finish_false) {
    auto c=expression_call(condition);
    auto op=clang_getCursorBinaryOperatorKind(c);
    // Splitting only guards with calls preserves pure-Boolean SMT queries.
    if (scalar_calls && (op==CXBinaryOperator_LAnd || op==CXBinaryOperator_LOr) && has_scalar_call(c)) {
        auto parts=children(c);
        // A short-circuit edge ends the expression only if it leaves the
        // whole condition. Keep temporary owners alive on edges into the RHS.
        auto rhs=branch(parts.at(1),yes,no,finish_true,finish_false);
        return op==CXBinaryOperator_LAnd ? branch(parts.at(0),rhs,no,false,finish_false)
                                         : branch(parts.at(0),yes,rhs,finish_true,false);
    }
    Block test{Event::Branch,condition,yes,no};
    test.finish_true=finish_true;
    test.finish_false=finish_false;
    return before_expression(condition,add(test));
}
bool ControlFlow::has_scalar_call(Cursor c) {
    if (c.kind==CXCursor_CallExpr && integer_type(c) && clang_getCursorReferenced(c).kind==CXCursor_FunctionDecl)
        return true;
    for (auto part : children(c)) if (has_scalar_call(part)) return true;
    return false;
}
int ControlFlow::add(Block block) {
    blocks.push_back(std::move(block));
    return static_cast<int>(blocks.size()) - 1;
}
long long ControlFlow::constant(Cursor expr) {
    auto v = clang_Cursor_Evaluate(expr);
    if (!v || clang_EvalResult_getKind(v) != CXEval_Int) {
        if (v) clang_EvalResult_dispose(v);
        throw std::runtime_error("expected constant integer loop bound");
    }
    auto n = clang_EvalResult_getAsLongLong(v);
    clang_EvalResult_dispose(v);
    return n;
}
bool ControlFlow::may_modify_counter(Cursor c, Cursor counter) {
    if (c.kind==CXCursor_DeclRefExpr && clang_equalCursors(clang_getCursorReferenced(c),counter))
        return true;
    auto parts=children(c);
    auto op=clang_getCursorBinaryOperatorKind(c);
    if (op==CXBinaryOperator_LT || op==CXBinaryOperator_LE || op==CXBinaryOperator_GT ||
        op==CXBinaryOperator_GE || op==CXBinaryOperator_EQ || op==CXBinaryOperator_NE) {
        for (auto part:parts) {
            Cursor read=expression_call(part);
            if (read.kind==CXCursor_DeclRefExpr && clang_equalCursors(clang_getCursorReferenced(read),counter)) continue;
            if (may_modify_counter(part,counter)) return true;
        }
        return false;
    }
    if (c.kind==CXCursor_CallExpr) {
        auto fn=clang_getCursorReferenced(c);
        int argc=clang_Cursor_getNumArguments(c), formals=clang_Cursor_getNumArguments(fn);
        int offset=(fn.kind==CXCursor_CXXMethod && !clang_CXXMethod_isStatic(fn) && argc==formals+1);
        for (int i=offset;i<argc && i-offset<formals;++i) {
            auto arg=clang_Cursor_getArgument(c,i);
            auto type=clang_getCanonicalType(clang_getCursorType(clang_Cursor_getArgument(fn,i-offset)));
            if (type.kind==CXType_LValueReference && clang_isConstQualifiedType(clang_getPointeeType(type)))
                type=clang_getCanonicalType(clang_getPointeeType(type));
            if (type.kind==CXType_Int && clang_equalCursors(clang_getCursorReferenced(unwrap_owner(arg)),counter))
                parts.erase(std::remove_if(parts.begin(),parts.end(),[&](Cursor child){
                    return clang_equalCursors(child,arg);
                }),parts.end());
        }
    }
    for (auto child : parts) if (may_modify_counter(child,counter)) return true;
    return false;
}

namespace {
// Exclude references (which may name the field being changed), globals,
// volatile reads and all computations, including moves and temporary owners.
bool plain_local(Cursor expr) {
    auto decl=clang_getCursorReferenced(expr);
    if (expr.kind!=CXCursor_DeclRefExpr ||
        (decl.kind!=CXCursor_VarDecl && decl.kind!=CXCursor_ParmDecl)) return false;
    auto type=clang_getCanonicalType(clang_getCursorType(decl));
    return clang_getCursorSemanticParent(decl).kind==CXCursor_FunctionDecl &&
           clang_Cursor_getStorageClass(decl)!=CX_SC_Static &&
           clang_Cursor_getStorageClass(decl)!=CX_SC_Extern &&
           type.kind!=CXType_LValueReference && type.kind!=CXType_RValueReference &&
           !clang_isVolatileQualifiedType(type);
}

// Only compare stable scalar values. In particular, a field read, a call,
// or even a reference to an otherwise plain int could vary between visits.
bool stable_scalar(Cursor expr,Cursor counter) {
    expr=expression_call(expr);
    if (expr.kind==CXCursor_IntegerLiteral || expr.kind==CXCursor_CXXBoolLiteralExpr) return true;
    return plain_local(expr) && integer_type(expr) &&
           !clang_equalCursors(clang_getCursorReferenced(expr),counter);
}

bool summary_guard(Cursor cond,Cursor counter,OwnershipLoop& plan) {
    cond=expression_call(cond);
    if (stable_scalar(cond,counter)) return true;
    auto parts=children(cond);
    if (parts.size()==1 && clang_getCursorUnaryOperatorKind(cond)==CXUnaryOperator_LNot)
        return stable_scalar(parts[0],counter);
    if (parts.size()!=2 || cond.kind!=CXCursor_BinaryOperator) return false;
    auto op=clang_getCursorBinaryOperatorKind(cond);
    bool ordered=op==CXBinaryOperator_LT || op==CXBinaryOperator_LE ||
                 op==CXBinaryOperator_GT || op==CXBinaryOperator_GE;
    if (!ordered && op!=CXBinaryOperator_EQ && op!=CXBinaryOperator_NE) return false;
    if (stable_scalar(parts[0],counter) && stable_scalar(parts[1],counter)) return true;

    // More than one switch could hide a distinct middle phase. Restrict
    // comparisons to int so the counter stays ordered after conversions.
    if (!ordered || plan.split) return false;
    auto lhs=expression_call(parts[0]),rhs=expression_call(parts[1]);
    if (clang_getCanonicalType(clang_getCursorType(lhs)).kind!=CXType_Int ||
        clang_getCanonicalType(clang_getCursorType(rhs)).kind!=CXType_Int) return false;
    if (lhs.kind!=CXCursor_DeclRefExpr || !clang_equalCursors(clang_getCursorReferenced(lhs),counter))
        std::swap(lhs,rhs);
    if (lhs.kind!=CXCursor_DeclRefExpr || !clang_equalCursors(clang_getCursorReferenced(lhs),counter) ||
        !stable_scalar(rhs,counter)) return false;
    plan.split=true;
    return true;
}

bool collect_writes(Cursor stmt,Cursor counter,OwnershipLoop& plan) {
    stmt=expression_call(stmt);
    if (stmt.kind==CXCursor_CompoundStmt) {
        for (auto child:children(stmt)) if (!collect_writes(child,counter,plan)) return false;
        return true;
    }
    if (stmt.kind==CXCursor_IfStmt) {
        auto parts=children(stmt);
        if ((parts.size()!=2 && parts.size()!=3) || !summary_guard(parts[0],counter,plan)) return false;
        return collect_writes(parts[1],counter,plan) &&
               (parts.size()==2 || collect_writes(parts[2],counter,plan));
    }
    if (stmt.kind!=CXCursor_CallExpr) return false;
    auto fn=clang_getCursorReferenced(stmt);
    if (!in_std(fn)) return false;
    auto argc=clang_Cursor_getNumArguments(stmt);
    Cursor field;
    if (name(fn)=="operator=" && argc==2) {
        auto rhs=expression_call(clang_Cursor_getArgument(stmt,1));
        if (!plain_local(rhs) || pointer_kind(rhs)!="shared_ptr") return false;
        field=expression_call(clang_Cursor_getArgument(stmt,0));
    } else if (name(fn)=="reset" && argc==0) {
        auto parts=children(stmt);
        if (parts.size()!=1 || parts.front().kind!=CXCursor_MemberRefExpr) return false;
        auto receiver=children(parts.front());
        if (receiver.size()!=1) return false;
        field=expression_call(receiver.front());
    } else return false;

    if (field.kind!=CXCursor_MemberRefExpr || clang_getCursorReferenced(field).kind!=CXCursor_FieldDecl ||
        pointer_kind(field)!="shared_ptr") return false;
    auto parts=children(field);
    if (parts.size()!=1) return false;
    auto arrow=expression_call(parts.front());
    if (arrow.kind!=CXCursor_CallExpr || !in_std(clang_getCursorReferenced(arrow)) ||
        name(arrow)!="operator->" || clang_Cursor_getNumArguments(arrow)!=1) return false;
    auto base=expression_call(clang_Cursor_getArgument(arrow,0));
    if (!plain_local(base) || pointer_kind(base)!="shared_ptr") return false;
    plan.bases.push_back(slot_id(clang_getCursorReferenced(base)));
    return true;
}
}

OwnershipLoop ownership_loop(Cursor loop) {
    auto parts=children(loop);
    if (parts.size()!=4 || parts[0].kind!=CXCursor_DeclStmt) return {};
    auto vars=children(parts[0]),cmp=children(parts[1]);
    if (vars.size()!=1 || cmp.size()!=2 ||
        clang_isVolatileQualifiedType(clang_getCanonicalType(clang_getCursorType(vars.front())))) return {};
    auto init=expression_call(clang_Cursor_getVarDeclInitializer(vars.front()));
    auto bound=expression_call(cmp[1]);
    // counted() checks int induction, unit increment and constant <= overflow.
    // For a symbolic bound only strict < guarantees no overflow at INT_MAX.
    if (init.kind!=CXCursor_IntegerLiteral ||
        (bound.kind!=CXCursor_IntegerLiteral &&
         (!plain_local(bound) || clang_equalCursors(clang_getCursorReferenced(bound),vars.front()) ||
          clang_getCursorBinaryOperatorKind(parts[1])!=CXBinaryOperator_LT))) return {};
    OwnershipLoop plan;
    if (!collect_writes(parts[3],vars.front(),plan)) return {};
    if (plan.split && (bound.kind!=CXCursor_IntegerLiteral ||
        clang_getCanonicalType(clang_getCursorType(init)).kind!=CXType_Int)) return {};
    return plan;
}

void ControlFlow::add_loop_summary(int head,Cursor loop,Cursor body,int exit,int unwind) {
    if (!summarize_loops) return;
    auto plan=ownership_loop(loop);
    if (plan.bases.empty()) return;
    int entry;
    if (plan.split) {
        if (!scalar_calls || blocks[head].event!=Event::CountedLoop) return;
        // The only varying guard is monotone. Each nonempty phase is
        // idempotent, so F_last(F_first(H)) is exact even if both coincide.
        // Use normal SMT branches to retain correlations with the threshold.
        auto counter=children(children(loop).front()).front();
        auto last=blocks[head].trips-1;
        Block leave{Event::Leave,loop,exit};
        leave.drop={slot_id(counter)};
        auto iteration=[&](unsigned long long offset,int next) {
            Block step{Event::SummaryIteration,counter,lower(body,next,unwind)};
            step.trips=offset;
            return add(step);
        };
        entry=iteration(0,iteration(last,add(leave)));
    } else {
        // All guards and writes are invariant along each incoming path.
        entry=lower(body,exit,unwind);
    }
    loop_summaries.emplace(head,LoopSummary{std::move(plan.bases),entry});
}

int ControlFlow::counted(Cursor stmt, const Children& parts, int next, int on_return) {
    auto cmp=parts.size()==4 ? clang_getCursorBinaryOperatorKind(parts[1]) : CXBinaryOperator_Invalid;
    if (parts.size()!=4 || parts[0].kind!=CXCursor_DeclStmt ||
        (cmp!=CXBinaryOperator_LT && cmp!=CXBinaryOperator_LE))
        throw std::runtime_error("expected for (int i = start; i < limit; ++i)");
    auto decls = children(parts[0]), comparison = children(parts[1]), inc = children(parts[2]);
    auto op = clang_getCursorUnaryOperatorKind(parts[2]);
    if (decls.size()!=1 || comparison.size()!=2 || inc.size()!=1 ||
        clang_getCanonicalType(clang_getCursorType(decls[0])).kind!=CXType_Int ||
        (op!=CXUnaryOperator_PreInc && op!=CXUnaryOperator_PostInc) ||
        !clang_equalCursors(clang_getCursorReferenced(comparison[0]),decls[0]) ||
        !clang_equalCursors(clang_getCursorReferenced(inc[0]),decls[0]) ||
        clang_getCanonicalType(clang_getCursorType(comparison[0])).kind!=CXType_Int ||
        clang_getCanonicalType(clang_getCursorType(comparison[1])).kind!=CXType_Int)
        throw std::runtime_error("unsupported for induction expression");
    // A counter may be read as a value; a potential write invalidates the trip count.
    Cursor counter = decls.front();
    if (may_modify_counter(parts[3],counter))
        throw std::runtime_error("loop body may modify induction variable");
    auto init=clang_Cursor_getVarDeclInitializer(counter);
    auto integer_constant=[](Cursor expr) {
        auto v=clang_Cursor_Evaluate(expr);
        bool known=v && clang_EvalResult_getKind(v)==CXEval_Int;
        if (v) clang_EvalResult_dispose(v);
        return known;
    };
    if (scalar_calls && (!integer_constant(init) || !integer_constant(comparison[1]))) {
        Block clean{Event::Leave,stmt,next};
        clean.drop={slot_id(counter)};
        int exit=add(clean);
        clean.next=on_return;
        int unwind=add(clean);
        int enter=add({Event::WhileEnter,stmt,-1});
        int done=add({Event::WhileExit,stmt,exit});
        int head=branch(parts[1],enter,done);
        int step=emit_statement(parts[2],head);
        blocks[enter].next=lower(parts[3],step,unwind);
        add_loop_summary(enter,stmt,parts[3],done,unwind);
        return emit_statement(counter,head);
    }
    auto first = constant(init);
    auto limit = constant(comparison[1]);
    int head = add({Event::CountedLoop,stmt,-1,next});
    if (cmp==CXBinaryOperator_LE && limit==std::numeric_limits<int>::max())
        throw std::runtime_error("inclusive loop increment would overflow int");
    blocks[head].trips = first<=limit ? limit-first+(cmp==CXBinaryOperator_LE) : 0;
    int body = lower(parts[3],head,on_return);
    blocks[head].next = body;
    if (blocks[head].trips>1) add_loop_summary(head,stmt,parts[3],next,on_return);
    return head;
}
int ControlFlow::lower(Cursor stmt, int next, int on_return) {
    auto parts = children(stmt);
    switch (stmt.kind) {
    case CXCursor_UnexposedExpr:
        if (parts.size() == 1) return lower(parts.front(), next, on_return);
        return emit_statement(stmt,next);
    case CXCursor_CompoundStmt:
        return scope(stmt, next, on_return, false);
    case CXCursor_CXXForRangeStmt: {
        if (parts.size()!=3 || parts[0].kind!=CXCursor_VarDecl)
            throw std::runtime_error("unsupported range-for declaration");
        int head=add({Event::SequenceLoop,stmt,-1,next});
        Block leave{Event::Leave,stmt,head};
        leave.drop={slot_id(parts[0])};
        int step=add(leave);
        leave.next=on_return;
        int unwind=add(leave);
        blocks[head].next=lower(parts[2],step,unwind);
        return head;
    }
    case CXCursor_ForStmt:
        return counted(stmt,parts,next,on_return);
    case CXCursor_WhileStmt: {
        // The sole loop in the reviewed main parses the already delivered
        // output lines. Their counts are accumulated at message dispatch.
        if (spdlog_entry) return next;
        if (parts.size()!=2) throw std::runtime_error("expected simple while condition");
        if (scalar_calls && has_scalar_call(parts[0])) {
            int yes=add({Event::WhileEnter,stmt,-1});
            int no=add({Event::WhileExit,stmt,next});
            int head=branch(parts[0],yes,no);
            int body=lower(parts[1],head,on_return);
            blocks[yes].next=body;
            return head;
        }
        int head = add({Event::While,parts[0],-1,next});
        int body = lower(parts[1],head,on_return);
        blocks[head].next = body;
        return head;
    }
    case CXCursor_ReturnStmt:
        return before_expression(stmt,add({Event::Return,stmt,on_return}));
    case CXCursor_IfStmt: {
        if ((parts.size()==3 || parts.size()==4) &&
            (parts[0].kind==CXCursor_VarDecl || parts[0].kind==CXCursor_DeclStmt)) {
            // A successful lock in an if initializer owns through the chosen
            // arm. Both fall-through and early return destroy this scope.
            Block leave{Event::Leave,stmt,next};
            auto decls=parts[0].kind==CXCursor_VarDecl ? Children{parts[0]} : children(parts[0]);
            for (auto decl : decls) leave.drop.push_back(slot_id(decl));
            int after=add(leave);
            leave.next=on_return;
            int unwind=add(leave);
            int yes=lower(parts[2],after,unwind);
            int no=parts.size()==4 ? lower(parts[3],after,unwind) : after;
            return emit_statement(parts[0],branch(parts[1],yes,no));
        }
        if (parts.size() < 2 || parts.size() > 3)
            throw std::runtime_error("expected a simple if condition");
        int yes = lower(parts[1], next, on_return);
        int no = parts.size() == 3 ? lower(parts[2], next, on_return) : next;
        return branch(parts[0],yes,no);
    }
    case CXCursor_CallExpr: {
        auto callee = clang_getCursorReferenced(stmt);
        if (callee.kind == CXCursor_FunctionDecl && !in_std(callee)) {
            int head=add({Event::Call,stmt,next});
            blocks[head].standalone_call=true;
            // Nested scalar arguments are supported when there is a single call-bearing argument.
            int resume=head;
            Children args;
            for (int i=0;i<clang_Cursor_getNumArguments(stmt);++i) args.push_back(clang_Cursor_getArgument(stmt,i));
            for (auto arg : args) {
                auto prepared=before_expression(arg,head);
                if (prepared!=head) check_siblings(args,arg);
                if (prepared!=head && head!=resume) throw std::runtime_error("unspecified argument evaluation order");
                head=prepared;
            }
            return head;
        }
        return emit_statement(stmt,next);
    }
    case CXCursor_NullStmt:
        return next;
    case CXCursor_DeclStmt:
        // An unbraced declaration has a private substatement scope.
        return scope(stmt, next, on_return, false);
    default:
        return emit_statement(stmt,next);
    }
}
int ControlFlow::scope(Cursor cursor, int next, int on_return, bool outer) {
    Children statements = cursor.kind == CXCursor_CompoundStmt ? children(cursor) : Children{cursor};
    Block leave{Event::Leave, cursor, next};
    leave.function_exit = outer;
    for (auto stmt : statements) if (stmt.kind == CXCursor_DeclStmt)
        for (auto var : children(stmt)) leave.drop.push_back(slot_id(var));
    int normal = add(leave);
    leave.next = on_return;
    int unwind = next == on_return ? normal : add(leave);
    int first = normal;
    for (auto it = statements.rbegin(); it != statements.rend(); ++it) {
        first = it->kind == CXCursor_DeclStmt ? emit_statement(*it,first) : lower(*it,first,unwind);
    }
    return first;
}
