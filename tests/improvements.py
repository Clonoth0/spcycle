"""Exercise default SMT, symbolic loop bounds, search orders and generic owning containers."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from repair_replay import check_repairs

tool=Path(sys.argv[1]).resolve()
src=Path(__file__).with_name("improvement_cases.cpp").resolve()
pair=src.with_name("smt_cases.cpp")
loops=src.with_name("loop_summary_cases.cpp")
references=src.with_name("reference_cases.cpp")

def check_references(analyze,work,compiler):
    native=work/"references.exe"
    subprocess.run([compiler,"-std=c++17","-DNATIVE_REPLAY",references,"-o",native],check=True)
    results=subprocess.check_output([native],text=True,timeout=10)
    expected={name:int(value) for name,value in (row.split() for row in results.splitlines())}
    assert {name for name,value in expected.items() if not value}=={
        "vector_value","list_reference","moved_comparison","independent_arguments",
        "macro_equal","separate_if_initializers","observer_before_release"}
    for mode in ("smt","interval"):
        d=analyze("branch_reference","--constraint-engine",mode,file=references)
        assert d["analysis_status"]=="complete" and d["live_groups"]==[0,1],(mode,d)
        diag,=d["diagnostics"]
        if mode=="smt":
            assert diag["witness"]["replace"] is True,diag
        else:
            assert diag["conditions"]==[{"parameter":"replace","value":True}],diag
        for entry,count in expected.items():
            if entry in ("short_circuit_lifetime","macro_cycles") and mode=="interval":
                continue  # integer calls and local integer comparisons require SMT
            d=analyze(entry,"--constraint-engine",mode,file=references)
            assert d["analysis_status"]=="complete" and d["boundary_reached"],(entry,mode,d)
            assert len(d["diagnostics"])==count and d["live_groups"]==[count],(entry,mode,d)
        for entry in ("destroyed_field","erased_reference","growing_vector","conditional_reference"):
            d=analyze(entry,"--constraint-engine",mode,file=references)
            assert d["analysis_status"]=="inconclusive",(entry,mode,d)
        for entry in ("argument_order","element_order"):
            d=analyze(entry,"--constraint-engine",mode,file=references)
            assert d["analysis_status"]=="inconclusive" and "order-dependent" in d["limitation"],(entry,mode,d)

    # Both self-loops must be removed even when the guard uses macro locals.
    candidate=work/"temporary.fields"
    for entry in ("two_cycles","macro_cycles"):
        for fields,status in (("Node::first","REJECTED"),("Node::next","REJECTED"),
                              ("Node::first\nNode::next","VERIFIED_WITHIN_BOUNDS")):
            candidate.write_text(fields+"\n")
            d=analyze(entry,"--verify-fields",candidate,file=references)
            assert d["repair_verification"]["status"]==status,(entry,d)
        d=analyze(entry,"--repair","maxsmt","--verify-repair",file=references)
        if d["repair_verification"]["status"]=="VERIFIED_WITHIN_BOUNDS":
            joint=d["joint_repair"]
            fields={f["field"] for f in joint["fields"] if f["field_id"] in joint["selected"]}
            assert fields=={"Node::first","Node::next"},(entry,d)
        else:
            assert d["repair_verification"]["status"]=="REJECTED",(entry,d)
    # Only 'first' is visible at exit in two_cycles. Both writes are visible in macro_cycles.
    d=analyze("two_cycles","--repair","exit-reset",file=references)
    assert d["status"]=="NO_REPAIR_IN_CURRENT_SPACE" and not d["edits"],d
    d=analyze("macro_cycles","--repair","exit-reset",file=references)
    edits="".join(e["new"] for e in d["edits"])
    assert d["status"]=="VERIFIED_WITHIN_BOUNDS" and "first.reset()" in edits and "next.reset()" in edits,d

def check_loop_summaries(analyze,work):
    def summary(entry,*opts):
        return analyze(entry,"--loop-summary",*opts,file=loops)

    default=analyze("many_copies",file=loops)
    assert default["cutoffs"]==["max_loop_iterations"] and "summarized_loops" not in default
    for mode in ("smt","interval"):
        d=summary("many_copies","--constraint-engine",mode,"--max-loop-iterations","1")
        assert d["analysis_status"]=="complete" and d["summarized_loops"]==1,d
        assert d["witnesses"]==1 and d["live_groups"]==[1],d
    assert summary("many_copies","--max-loop-iterations","0")["cutoffs"]==["max_loop_iterations"]
    d=summary("no_copies","--max-loop-iterations","0")
    assert d["analysis_status"]=="complete" and not d["diagnostics"] and not d["summarized_loops"],d
    d=summary("conditional_copies")
    assert d["analysis_status"]=="complete" and d["summarized_loops"]==1,d
    assert d["live_groups"]==[0,1] and d["diagnostics"][0]["witness"]["n"]>0,d
    d=summary("guarded_pair","--max-loop-iterations","1")
    assert d["analysis_status"]=="complete" and d["summarized_loops"]==1,d
    assert d["live_groups"]==[0,2] and d["diagnostics"][0]["witness"]["n"]>100,d

    # Compare the observable result to normal execution with sufficient budget.
    for entry,live in (("pair_copies",2),("clear_cycle",0),("same_target",0)):
        full=analyze(entry,"--max-loop-iterations","8",file=loops)
        fast=summary(entry)
        assert fast["summarized_loops"]==1 and fast["analysis_status"]=="complete",fast
        assert fast["live_groups"]==[live] and fast["explored_states"]<full["explored_states"],fast
        # Unrolling records an SSA equality for every induction variable value.
        for report in (fast,full):
            for diag in report["diagnostics"]:
                diag.pop("smt_conditions")
        for key in ("diagnostics","objects","witnesses","lifetime_snapshots","cutoffs"):
            assert fast[key]==full[key],(entry,key,fast[key],full[key])

    for entry in ("last_iteration","allocations","dependent_read","alias_base","changing_bound","inclusive_bound"):
        d=summary(entry)
        assert d["summarized_loops"]==0 and "max_loop_iterations" in d["cutoffs"],(entry,d)
    assert summary("last_iteration","--max-loop-iterations","8")["witnesses"]==1
    for entry,live in (("moved_source",0),("referenced_source",1)):
        d=summary(entry)
        assert d["analysis_status"]=="complete" and d["summarized_loops"]==0,d
        assert d["live_groups"]==[live],d
    d=summary("sequential_summaries")
    assert d["analysis_status"]=="complete" and d["summarized_loops"]==2,d
    assert d["live_groups"]==[0] and not d["diagnostics"],d
    d=summary("overflow_at_increment")
    assert d["analysis_status"]=="inconclusive" and d["summarized_loops"]==0,d
    assert any(u["witness"]["n"]==2147483647 for u in d["undefined_behavior"]),d

    d=summary("invariant_choice","--max-loop-iterations","1")
    assert d["analysis_status"]=="complete" and d["summarized_loops"]==1,d
    witness=d["diagnostics"][0]["witness"]
    assert d["live_groups"]==[0,1] and witness["keep"] and witness["n"]>0,d

    # Unrolling distinguishes every switch point. The summary groups all
    # switches inside the loop, but must still report the same two edges.
    full=analyze("separate_phases","--max-loop-iterations","8",file=loops)
    fast=summary("separate_phases","--max-loop-iterations","1")
    assert fast["analysis_status"]==full["analysis_status"]=="complete",fast
    assert fast["summarized_loops"]==1 and fast["explored_states"]<full["explored_states"],fast
    assert fast["live_groups"]==full["live_groups"]==[0,2],fast
    assert {d["witness"]["cut"] for d in full["diagnostics"]}==set(range(4,11)),full
    assert fast["diagnostics"] and all(3<d["witness"]["cut"]<=10 for d in fast["diagnostics"]),fast
    assert all(d["edges"]==full["diagnostics"][0]["edges"] for d in fast["diagnostics"]),fast
    d=summary("separate_phases","--repair","maxsmt","--verify-repair")
    assert d["repair_verification"]["status"]=="VERIFIED_WITHIN_BOUNDS",d
    d=summary("phase_overwrite")
    assert d["analysis_status"]=="complete" and d["summarized_loops"]==1,d
    assert d["live_groups"]==[0] and not d["diagnostics"],d

    for entry in ("middle_only","changing_choice","symbolic_end"):
        d=summary(entry)
        assert d["summarized_loops"]==0 and d["analysis_status"]=="inconclusive",(entry,d)
    assert summary("middle_only","--max-loop-iterations","8")["witnesses"]==1
    d=summary("pair_copies","--repair","maxsmt","--verify-repair")
    assert d["repair_verification"]["status"]=="VERIFIED_WITHIN_BOUNDS",d
    d=summary("pair_copies","--repair","exit-reset")
    assert d["status"]=="VERIFIED_WITHIN_BOUNDS" and d["edits"],d

    # The first visit passes, the second must fail even with the option on.
    def line(marker):
        return next(i for i,s in enumerate(loops.read_text().splitlines(),1) if marker in s)
    access=line("checked access")
    rule=work/"loop.behavior"
    rule.write_text(f"second_visit repeated_check live_before {line('checked allocation')} {access}\n")
    candidate=work/"unchanged.fields"
    candidate.write_text("")
    d=summary("repeated_check","--verify-fields",candidate,"--behavior-contracts",rule)
    assert d["repair_verification"]["status"]=="REJECTED",d
    d=summary("repeated_check","--boundary-line",str(access))
    assert d["summarized_loops"]==0 and d["boundary_reached"],d

with tempfile.TemporaryDirectory() as t:
    work=Path(t)
    compiler=shutil.which("g++") or "clang++"
    db=[dict(directory=str(s.parent),file=str(s),arguments=[compiler,"-std=c++17","-c",str(s)]) for s in (src,pair,loops,references)]
    (work/"compile_commands.json").write_text(json.dumps(db))
    def analyze(entry, *opts, file=src):
        return json.loads(subprocess.check_output([tool,"-p",work,"--entry",entry,"--format","json",*opts,file],timeout=35))
    check_references(analyze,work,compiler)
    check_repairs(tool,compiler)
    subprocess.run([sys.executable, src.with_name("ownership_diff.py"), tool,
                    "--compiler", compiler, "--quick", "--strict"], check=True)
    check_loop_summaries(analyze,work)
    for strategy in ("bfs","dfs","coverage"):
        for entry,count in (("exclusive_pair",0),("feasible_pair",1)):
            d=analyze(entry,"--search",strategy,file=pair)
            assert d["constraint_backend"]=="smt" and d["analysis_status"]=="complete" and len(d["diagnostics"])==count,d
    for entry,count in (("vector_cycle",1),("list_release",0),("keyed_cycle",1),("keyed_overwrite",0),("string_map_cycle",1),("symbolic_bound",1)):
        d=analyze(entry)
        assert d["analysis_status"]=="complete" and d["boundary_reached"] and len(d["diagnostics"])==count,(entry,d)
        if entry=="symbolic_bound":
            assert d["diagnostics"][0]["witness"]["n"]==3,d
    regular=analyze("redundant_guard")
    merged=analyze("redundant_guard","--state-merge")
    assert merged["merged_branches"]==2 and merged["explored_states"]<regular["explored_states"],merged
    assert regular["analysis_status"]==merged["analysis_status"]=="complete"
    assert all(any(x["ownership"]=="retained" for x in d["diagnostics"]) for d in (regular,merged))
    assert "max_loop_iterations" in analyze("budgeted_loop")["cutoffs"]
    for entry in ("empty_read","symbolic_key","unknown_container_user"):
        assert analyze(entry)["analysis_status"]=="inconclusive",entry
    for entry,status in (("exclusive_pair","NOT_APPLICABLE"),("feasible_pair","VERIFIED_WITHIN_BOUNDS")):
        d=analyze(entry,"--repair","exit-reset",file=pair)
        assert d["status"]==status and bool(d["edits"])==(entry=="feasible_pair"),(entry,d)
    usage=src.parents[1]/"examples/field_usage.cpp"
    db.append(dict(directory=str(usage.parent),file=str(usage),arguments=[compiler,"-std=c++17","-c",str(usage)]))
    (work/"compile_commands.json").write_text(json.dumps(db))
    for opts,allowed in (([],False),(["--ignore-static-usage"],True)):
        d=analyze("write_cycle","--repair","maxsmt",*opts,file=usage)
        fields=[f for f in d["joint_repair"]["fields"] if f["field"].endswith("Write::peer")]
        assert len(fields)==1 and fields[0]["allowed"]==allowed,(opts,d)
    native=work/"native.exe"
    subprocess.run([compiler,"-std=c++17","-DNATIVE_REPLAY",src,"-o",native],check=True)
    subprocess.run([native],check=True)
