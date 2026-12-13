"""Exercise distinct token lifetime rules and ordered dispatch with the real upstream headers."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root=Path(__file__).resolve().parents[1]
src=root/"tests/subscription_cases.cpp"
tool=Path(sys.argv[1]).resolve()
libs=root/"build-acceptance"
boost=Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost"))
with tempfile.TemporaryDirectory() as tmp:
    work=Path(tmp)
    (work/"boost").symlink_to(boost,target_is_directory=True)
    groups=[
        ("BT",libs/"BehaviorTree.CPP-4.6.2/include","behaviortree_cpp/utils/signal.h",
         [("copied_bt_token",True),("bt_last_copy_dropped",False)]),
        ("SIGNALS",work,"boost/signals2.hpp",[("independent_connections",True),("ordered_delivery",True),("no_cross_receiver",False),
         ("live_installer",True),("cancel_before_writer",False)]),
        ("SPD",libs/"spdlog-1.14.1/include","spdlog/sinks/callback_sink.h",[("default_severity",False),
         ("severity_and_thread",True),("parameterized_thread",True),("payload_read",None)]),
        ("SPD_NO_THREAD",libs/"spdlog-1.14.1/include","spdlog/sinks/callback_sink.h",
         [("parameterized_thread",False)])]
    for group,include,header,entries in groups:
        if not (include/header).is_file():
            print("missing pinned headers:",include/header); sys.exit(77)
        arguments=[sys.argv[2],"-std=c++17","-pthread","-I"+str(include),"-DTEST_"+group,"-c",str(src)]
        if group=="SPD_NO_THREAD":
            arguments.extend(["-DTEST_SPD", "-DSPDLOG_NO_THREAD_ID"])
        (work/"compile_commands.json").write_text(json.dumps([dict(directory=tmp,file=str(src),arguments=arguments)]))
        for entry,expected in entries:
            d=json.loads(subprocess.check_output([tool,"-p",work,"--entry",entry,"--format","json",src],timeout=90))
            if entry=="independent_connections":
                patch=json.loads(subprocess.check_output([tool,"-p",work,"--entry",entry,"--format","json",
                                                         "--repair","exit-reset",src],timeout=90))
                assert patch["status"]=="VERIFIED_WITHIN_BOUNDS" and len(patch["edits"])==1,patch
            if expected is None:
                assert d["analysis_status"]=="inconclusive" and "payload read" in d["limitation"],(entry,d["limitation"])
            else:
                assert d["analysis_status"]=="complete" and d["boundary_reached"],(entry,d["limitation"])
                assert any(r["ownership"]=="retained" for r in d["diagnostics"])==expected,entry
print("Subscription lifetimes, live mutations, message levels, thread ID modes and payload limits passed.")
