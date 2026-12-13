"""Development fixtures only. The independent event-bus and library probes live in acceptance/m3."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

tool=Path(sys.argv[1]).resolve()
compiler=sys.argv[2]
src=Path(__file__).with_name("m3_callbacks.cpp").resolve()
summary=src.with_name("m3_library.json")
with tempfile.TemporaryDirectory() as directory:
    tmp=Path(directory)
    (tmp/"compile_commands.json").write_text(json.dumps([
        dict(directory=directory,file=str(src),arguments=[compiler,"-std=c++17","-c",str(src)])
    ]))
    def report(entry,*options):
        args=[tool,"-p",tmp,"--entry",entry,"--format","json","--library-summaries",summary,*options,src]
        return json.loads(subprocess.check_output(args,timeout=70))
    for entry,cycle in [("helper_callback",True),("helper_reset",False),
                         ("separate_members",False),("publish_member",True),
                         ("member_owner_live",True),("member_owner_scope",False),
                         ("multi_summary",True),("queue_release",False),("local_aliases",True),("sequence_publisher",True),("sequence_copy",True),
                         ("sequence_erase",False),("sequence_replace",False),("owner_range",True),
                         ("direct",True),("weak_lock",False),("relayed",True),
                         ("borrow_live_slot",False),("store_snapshot",True),
                         ("delivered_increment",True),("no_duplicate_delivery",False),
                         ("distinct_receivers",False),("overwrite_callback",False),("canceled",False),("copied_owner",True),("cleared_owner",False)]:
        d=report(entry)
        hits=[r for r in d["diagnostics"] if r["ownership"]=="retained"]
        assert d["analysis_status"]=="complete" and d["boundary_reached"] and bool(hits)==cycle,(entry,d["limitation"],hits)
        if entry=="direct":
            assert all(r["witness"]["trigger"] for r in hits)
    for entry,hit in (("callback_argument",True),("false_callback_argument",False)):
        d=report(entry)
        cycles=[item for item in d["diagnostics"] if item["ownership"]=="retained"]
        assert d["analysis_status"]=="complete" and bool(cycles)==hit,(entry,d["limitation"])
        assert all(row["witness"]["emit"] for row in cycles)
    for entry,reason in (("range_mutation","mutation during range"),("range_dangling","dangling")):
        d=report(entry)
        assert d["analysis_status"]=="inconclusive" and reason in d["limitation"], (entry,d["limitation"])
    d=report("sequence_publisher","--max-loop-iterations","1")
    assert "max_loop_iterations" in d["cutoffs"],d
    for entry in ("local_aliases","sequence_publisher","helper_callback","publish_member","multi_summary"):
        d=report(entry,"--repair","exit-reset")
        assert d["status"]=="VERIFIED_WITHIN_BOUNDS",d
    assert "empty summary queue" in report("empty_pop")["limitation"]
    assert report("empty_function")["analysis_status"]=="inconclusive"
    d=report("dangling")
    assert d["analysis_status"]=="inconclusive" and "dangling" in d["limitation"],d["limitation"]
    d=report("relayed","--repair","exit-reset")
    assert d["status"]=="VERIFIED_WITHIN_BOUNDS" and len(d["edits"])==1,(d["status"],d["reason"])
    assert "x->next.reset()" in d["edits"][0]["new"]
    d=report("direct","--max-call-depth","1")
    assert "max_call_depth" in d["cutoffs"]
    catalogue=tmp/"summaries"
    catalogue.mkdir()
    (catalogue/"rules.json").write_bytes(summary.read_bytes())
    cmd=[tool,"-p",tmp,"--entry","relayed","--format","json","--library-summaries",catalogue,src]
    assert json.loads(subprocess.check_output(cmd))["analysis_status"]=="complete"
    (catalogue/"duplicate.json").write_bytes(summary.read_bytes())
    invalid=subprocess.run(cmd,capture_output=True,text=True)
    assert invalid.returncode!=0 and "duplicate summary" in invalid.stderr
print("Callback copies, expiration, capture lifetime, summarized dispatch, exit repair and depth budget passed.")
