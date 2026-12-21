#pragma once
#include "engine/executor.hpp"
#include <map>

// libclang exposes statements and source ranges. Lower the supported structured
// subset to explicit CFG edges; return edges run the same lexical cleanups.
enum class Event { Statement, Branch, Leave, Return, Call, While, WhileEnter, WhileExit, CountedLoop, SummaryIteration, SequenceLoop };
struct Block {
    Event event;
    Cursor cursor;
    int next;
    int alternate = -1;
    std::vector<unsigned> drop;
    bool function_exit = false;
    unsigned long long trips = 0;
    bool standalone_call = false;
    bool finish_true = true, finish_false = true;
};

class VariantCheck;
class ControlFlow {
    std::vector<Block> blocks;
    struct LoopSummary {
        std::vector<unsigned> bases;
        int entry;
    };
    bool summarize_loops = false;
    std::map<int,LoopSummary> loop_summaries;
    void add_loop_summary(int head,Cursor loop,Cursor body,int exit,int unwind);
    bool scalar_calls = false;
    bool spdlog_entry = false;
    static bool reads_variable(Cursor c);
    static bool may_write_argument(Cursor c);
    static void check_siblings(const Children& parts,Cursor evaluated);
    int before_expression(Cursor c, int next);
    int emit_statement(Cursor c,int next);
    int branch(Cursor condition,int yes,int no,bool finish_true=true,bool finish_false=true);
    static bool has_scalar_call(Cursor c);
    int add(Block block);
    static long long constant(Cursor expr);
    static bool may_modify_counter(Cursor c, Cursor counter);
    int counted(Cursor stmt, const Children& parts, int next, int on_return);
    int lower(Cursor stmt, int next, int on_return);
    int scope(Cursor cursor, int next, int on_return, bool outer);
public:
    void run(Cursor entry_function, Cursor body, const Limits& limits, unsigned boundary, bool json, Clock::time_point start, VariantCheck* variant=nullptr);
};
