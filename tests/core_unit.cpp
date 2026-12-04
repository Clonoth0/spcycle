#include "engine/ownership_graph.hpp"
#include "smt_solver.hpp"
#include <iostream>

int main() {
    Edge edge{};
    std::vector<OwnershipArc> graph{{0,1,"a",edge},{1,0,"b",edge},{1,1,"c",edge}};
    if (cyclic_components(2,graph).size()!=1 ||
        cyclic_components(2,graph,"b")!=std::vector<std::vector<size_t>>{{1}})
        return 1;
    z3::context ctx;
    IntegerType integer{32,true};
    auto sum=binary_integer(CXBinaryOperator_Add,{ctx.bv_val(2147483647,32),{}},
                            {ctx.bv_val(1,32),{}},integer,integer,7);
    if (!sum || sum->checks.size()!=1 || !sum->checks[0].safe.simplify().is_false())
        return 2;
    SolverProfile profile;
    SmtSolver solver(clang_getNullCursor(),1000,{},profile,false);
    auto deadline=Clock::now()+std::chrono::seconds(5);
    auto path=solver.initial();
    if (solver.check(path,solver.boolean(false),1,deadline)) return 3;
    auto superset=solver.initial();
    solver.append(superset,solver.boolean(true));
    if (solver.check(superset,solver.boolean(false),2,deadline) ||
        solver.pruned_by_core!=1 || profile.path_queries!=1) return 4;
    auto sibling=solver.initial();
    if (!solver.check(sibling,solver.boolean(true),3,deadline)) return 5;
    std::cout << "Ownership SCC, signed overflow, core subsumption and sibling isolation passed\n";
}
