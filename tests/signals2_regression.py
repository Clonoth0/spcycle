"""Exercise resolved Boost calls on both branches and check the proposed capture edits."""
import json
import os
import subprocess
import tempfile
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"acceptance/phase21"))
from signals import OLD, study

boost = Path(os.getenv("BOOST_SIGNALS_INCLUDE", "/mnt/e/anaconda3/Library/include/boost"))
if not (boost/"signals2.hpp").is_file():
    print("Boost.Signals2 headers unavailable")
    sys.exit(77)
rows = study(Path(sys.argv[1]).resolve(), boost, None, debug=True)
expected = {
    "idle_refresh": ("Refresh::target", ["connect", "delivered"], ["connect", "expired_skip"]),
    "recursive_subscription": ("Subscription::target", ["connect", "delivered", "disconnect"], ["connect", "delivered"]),
    "disconnected": (None, ["connect", "disconnect"], []),
    "required_delivery": (None, ["connect", "delivered", "disconnect"], []),
}
for entry, (candidate, events, repaired_events) in expected.items():
    row = rows[entry]
    report = row["report"]
    assert not row["unknown"] and row["hit"] == bool(candidate), (entry, report["limitation"])
    traces = {t["input"]["keep"]:t for t in report["signals2_protocol"]}
    assert set(traces) == {True, False} and traces[False]["events"] == []
    assert [e["event"] for e in traces[True]["events"]] == events
    decision = report["cegis"]
    fields = report["joint_repair"]["fields"]
    if candidate:
        assert decision["status"] == "VERIFIED_WITHIN_BOUNDS"
        assert [f["field"] for f in fields if f["field_id"] in decision["selected"]] == [candidate]
        replay = decision["iterations"][-1]["verification"]["signals2_reexecution"]
        assert len(replay) == 2 and all(t["observers"][0]["verdict"] == "satisfied" for t in replay)
        keep, = (t for t in replay if t["input"]["keep"])
        assert [e["event"] for e in keep["events"]] == repaired_events
    else:
        assert not decision["selected"] and all(t["observers"][0]["verdict"] == "satisfied" for t in traces.values())
    if entry == "required_delivery":
        assert len(traces[True]["business"]["required_deliveries"]) == 1
        field, = fields
        assert (field["field"],field["action"],field["allowed"]) == ("Job::target","must_own",False)

# Two connections share a target. Disconnecting the first handle must leave
# the second slot active, including after both connection handles go out of scope.
with tempfile.TemporaryDirectory() as directory:
    root=Path(directory)
    (root/"boost").symlink_to(boost.resolve(),target_is_directory=True)
    src=root/"subscriptions.cpp"
    source=(OLD/"signals.cpp").read_text().split("int main(")[0]
    source += """
int dispatch_one(bool keep) {
    int writes=0;
    boost::signals2::signal<void()> dispatch;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    if(keep) {
        boost::signals2::connection first=dispatch.connect(Job{target});
        boost::signals2::connection second=dispatch.connect(Job{target});
        first.disconnect();
        first.disconnect();
    }
    target.reset();
    dispatch();
    dispatch.disconnect_all_slots();
    return observer.expired() + 10*writes;
}
int main() {return dispatch_one(false)==1 && dispatch_one(true)==11 ? 0 : 1;}
"""
    src.write_text(source)
    cli=["g++","-std=c++17","-pthread","-I",str(root)]
    (root/"compile_commands.json").write_text(json.dumps([dict(directory=directory,file=str(src),
                                                              arguments=cli+["-c",str(src)])]))
    subprocess.run(cli+[src,"-o",root/"probe"],check=True,timeout=120)
    subprocess.run([root/"probe"],check=True,timeout=10)
    cmd=[Path(sys.argv[1]).resolve(),"-p",root,"--entry","dispatch_one","--constraint-engine","smt",
         "--repair","maxsmt-cegis","--format","json",src]
    result=json.loads(subprocess.check_output(cmd,timeout=120))
    assert result["analysis_status"]=="complete" and not result["cegis"]["selected"],result["limitation"]
    keep,=(t for t in result["signals2_protocol"] if t["input"]["keep"])
    first,second,disconnect,delivery,last=keep["events"]
    assert [e["event"] for e in keep["events"]]==["connect","connect","disconnect","delivered","disconnect"]
    assert first["slot"]==disconnect["slot"] and second["slot"]==delivery["slot"]==last["slot"]!=first["slot"]
    assert keep["delivered"]==1 and keep["observers"][0]["verdict"]=="satisfied"
    src.write_text(source.replace("{ target->write(); }","{ target->write(); target->write(); }"))
    result=json.loads(subprocess.check_output(cmd,timeout=120))
    assert result["analysis_status"]=="inconclusive" and not result["cegis"]["selected"]
