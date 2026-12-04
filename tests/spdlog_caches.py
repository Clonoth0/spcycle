"""Exercise persistent owners in the reviewed single-worker schedule through the default CLI."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

from spdlog_cache_repair import apply_selected, verified_fields, EXPECTED
from spdlog_shutdown import ROOT, BASE, ARCH, PINS, REGISTRY, probe_spd, sha

CACHE = {
    "producer_cache": ("last_sender", "thread_local", {"released_after_drain", "queued_logger_expired_final", "sink_released"}),
    "worker_cache": ("last_delivered_", "pool_member", {"released_after_drain"}),
    "flush_cache": ("last_flushed", "thread_local", {"pool_expired_at_release"}),
    "sink_cache": ("last_sink", "static", {"sink_released"}),
}


def protocol(report):
    assert report["analysis_status"]=="complete" and report["boundary_reached"], report["limitation"]
    assert report["analysis_scope"]=="entry" and report["requested_boundary_line"] is None
    trace, = report["spdlog_protocol"]
    assert trace["live_after_termination"]==0
    assert trace["live_after_main_locals"]==report["live_groups"][0]
    assert {c["contract"] for c in trace["contracts"]} == {"pool_expired_at_release", "queued_logger_alive",
        "released_after_drain", "queued_logger_expired_final", "sink_released"}
    return trace


def check_cache(report, case):
    trace = protocol(report)
    field, storage, expected = CACHE[case]
    failed = {c["contract"]: c for c in trace["contracts"] if c["verdict"]=="violated"}
    assert set(failed)==expected, (case, failed)
    for metric, c in failed.items():
        assert c["field"]==field and c["object_instance"]>0 and c["line"]>0
        path, = c["cache_paths"]
        cache = path["cache"]
        assert cache["storage"]==storage and cache["name"]==field and cache["strength"]=="strong"
        assert cache["write"]["line"]>0 and cache["declaration"]==c["declaration"]
        assert cache["write"]["file"].endswith(".h") and cache["declaration"]["column"]>0
        edges = path["strong_path"]
        if case=="producer_cache" and metric=="sink_released":
            edge,=edges
            assert edge["field"]=="logger.sinks" and edge["from"]==cache["target"] and edge["to"]==c["object_instance"]
        else:
            assert not edges and cache["target"]==c["object_instance"]
    lifecycle = trace["cache_events"]
    actions = [e["action"] for e in lifecycle]
    if storage=="pool_member":
        ids={e["cache"]["owner_instance"] for e in lifecycle}
        assert len(ids)==2 and 0 not in ids and actions.count("member_destruction")==2
        assert trace["live_after_main_locals"]==0
    else:
        assert "overwrite" in actions and trace["live_after_main_locals"]>0
        expected_end = "main_thread_exit" if storage=="thread_local" else "static_destruction"
        assert actions[-1]==expected_end
        assert all(e["cache"]["owner_instance"]==0 for e in lifecycle)
    if case=="flush_cache":
        first=trace["events"][0]["pool"]
        assert next(e["line"] for e in trace["events"] if e["pool"]==first and e["event"]=="join_returned")==47
    return trace


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool",type=Path)
    parser.add_argument("compiler")
    parser.add_argument("--output",type=Path)
    args=parser.parse_args()
    archive=ROOT/"build-acceptance"/ARCH["spd"]
    if not archive.exists():
        print("Pinned spdlog archive unavailable")
        return 77
    assert sha(archive)==PINS["spd"]
    db=BASE/"compile_commands-spd.json"
    prior=json.loads((BASE/"injections-spd.json").read_text())
    assert sha(db)==prior["database_sha256"]
    mutations={r[1]:r[-1] for r in REGISTRY if r[1] in CACHE}
    producer,=mutations["producer_cache"]
    sink,=mutations["sink_cache"]
    def change(edit,old,new):
        path,before,after,count=edit
        assert old in after
        return (path,before,after.replace(old,new),count)
    weak=change(producer,"async_logger_ptr last_sender","std::weak_ptr<async_logger> last_sender")
    worker_tls=change(sink,"static spdlog::sink_ptr last_sink","static thread_local spdlog::sink_ptr last_sink")
    renamed=change(producer,"last_sender","recent_sender")
    side_effect=change(sink,"last_sink=sink;","last_sink=sink; last_sink.reset();")
    tasks={**mutations,"weak_producer":[weak],"worker_tls":[worker_tls],"renamed":[renamed],
           "two_caches":[producer,sink],"unreviewed":[side_effect],"dispatch_in_destructor":mutations["worker_cache"]}
    borrow=next(r[-1] for r in REGISTRY if r[1]=="queued_borrow")
    pool_field=next(r[-1] for r in REGISTRY if r[1]=="pool_owner")
    tasks["necessary_executor"]=[producer,*borrow]
    tasks.update(pool_owner=pool_field, queued_borrow=borrow, both_owner_fields=[*pool_field,*borrow])
    results={}
    with tempfile.TemporaryDirectory(prefix="spdlog-cache-") as directory:
        work=Path(directory)
        with tarfile.open(archive) as tar: tar.extractall(work,filter="data")
        src=work/"spdlog-1.14.1"; source=src/"final_probe.cpp"
        build=work/"build"; build.mkdir()
        old_root=Path(prior["compile_command"]["directory"]).parent
        (build/"compile_commands.json").write_bytes(db.read_bytes().replace(bytes(old_root),bytes(work)))
        for case, edits in tasks.items():
            code=probe_spd()
            if case=="dispatch_in_destructor":
                code=code.replace("    logger->flush();","    // let the destructor drain accepted",1)
            source.write_text(code)
            originals={p:(src/p).read_text() for p,*_ in edits}
            for path,old,new,count in edits:
                file=src/path; text=file.read_text()
                assert text.count(old)==count
                file.write_text(text.replace(old,new))
            def analyze(*options):
                return json.loads(subprocess.check_output([args.tool.resolve(),"-p",build,"--entry","main","--format","json",
                    "--constraint-engine","smt","--repair","maxsmt-cegis",*options,source],timeout=90))
            report=analyze()
            if case=="unreviewed":
                assert report["analysis_status"]=="inconclusive", report["analysis_status"]
                assert ("unreviewed spdlog" in report["limitation"] or
                        report["limitation"]=="unreviewed expression after cache transfer"), report["limitation"]
                assert not report["cegis"]["selected"]
                assert not report["spdlog_protocol"] and not report["cegis"]["selected"]
                results[case]=dict(limitation=report["limitation"])
            elif case in ("pool_owner","queued_borrow","both_owner_fields"):
                fields=verified_fields(report)
                expected={"pool_owner":{"thread_pool_"},"queued_borrow":{"worker_ptr"},
                          "both_owner_fields":{"thread_pool_","worker_ptr"}}[case]
                assert {f["field"].split("::")[-1] for f in fields}==expected
                assert all(len(f["use_edits"])==2 for f in fields)
                assert {f["field_id"] for f in fields}==set(report["joint_repair"]["required_protocol_ids"])
                if case=="both_owner_fields":
                    partial=[]
                    for field in fields:
                        choice=work/"one.field"
                        choice.write_text(field["field_id"]+"\n")
                        run=json.loads(subprocess.check_output([args.tool.resolve(),"-p",build,"--entry","main",
                            "--format","json","--constraint-engine","smt","--verify-fields",choice,source],timeout=90))
                        v=run["repair_verification"]
                        assert v["status"]=="REJECTED"
                        missing="queued" if field["action"]=="weaken_and_lock" else "pool_expired_at_release"
                        assert any(c["contract"]==missing for c in v["counterexamples"])
                        partial.append(dict(selected=field["field"],counterexamples=v["counterexamples"]))
                    policy=work/"repair.cost"
                    policy.write_text("forbid "+fields[0]["field_id"]+"\nallow "+fields[1]["field_id"]+" 1\n")
                    forbidden=analyze("--repair-cost",str(policy))
                    assert forbidden["cegis"]["status"]=="NO_REPAIR_IN_CURRENT_SPACE" and not forbidden["cegis"]["selected"]
                result=apply_selected(src,report)
                if case=="both_owner_fields": result["partial_repairs"]=partial
                clean=analyze()
                assert protocol(clean)["metrics"]==EXPECTED and not clean["cegis"]["selected"]
                if args.output:
                    exe=build/"owner_probe"
                    subprocess.run([args.compiler,"-std=c++11","-pthread","-I"+str(src/"include"),source,"-o",exe],check=True,timeout=120)
                    obs=json.loads(subprocess.check_output([exe],timeout=30))
                    assert obs==dict(EXPECTED,worker_stopped_final=1)
                    result["native"]=obs
                results[case]=result
            elif case=="necessary_executor":
                v=report["repair_verification"]
                assert v["status"]=="REJECTED" and not report["cegis"]["selected"],v
                assert any(c["contract"]=="queued" for c in v["counterexamples"])
                assert v["spdlog_reexecution"][0]["metrics"]["queued_delivered"]==0
                results[case]=dict(verification=v)
                if args.output:
                    # Independent counterfactual: with a weak message executor, the producer
                    # cache is the last strong owner until the gated worker resumes.
                    def native_delivery():
                        exe=build/"executor_probe"
                        subprocess.run([args.compiler,"-std=c++11","-pthread","-I"+str(src/"include"),source,"-o",exe],check=True,timeout=120)
                        return json.loads(subprocess.check_output([exe],timeout=30))
                    before=native_delivery()
                    file=src/producer[0]
                    content=file.read_text()
                    assert content.count(producer[2])==1
                    file.write_text(content.replace(producer[2],weak[2]))
                    after=native_delivery()
                    assert before["queued_delivered"]==before["queued_logger_alive"]==1
                    assert after["queued_delivered"]==after["queued_logger_alive"]==0
                    results[case].update(native_before=before,native_counterexample=after)
            else:
                trace=check_cache(report,case) if case in CACHE else protocol(report)
                fails={c["contract"]:c for c in trace["contracts"] if c["verdict"]=="violated"}
                events=trace["cache_events"]
                if case=="weak_producer":
                    assert not fails and trace["live_after_main_locals"]==0
                    assert all(e["cache"]["strength"]=="weak" for e in events)
                if case=="worker_tls":
                    exits=[e["cache"]["owner_instance"] for e in events if e["action"]=="worker_thread_exit"]
                    assert not fails and len(set(exits))==2 and 0 not in exits
                if case=="renamed":
                    assert set(fails)==CACHE["producer_cache"][2] and all(c["field"]=="recent_sender" for c in fails.values())
                if case=="two_caches":
                    assert {p["cache"]["name"] for p in fails["sink_released"]["cache_paths"]}=={"last_sender","last_sink"}
                    assert [e["action"] for e in events][-2:]==["main_thread_exit","static_destruction"]
                if case=="dispatch_in_destructor":
                    check_cache(report,"worker_cache")
                    assert any(e["action"]=="store" and e["probe_line"]==26 for e in events)
                if fails:
                    fields=verified_fields(report)
                    expected_names={p["cache"]["name"] for c in fails.values() for p in c["cache_paths"]}
                    assert {f["field"].split("::")[-1] for f in fields}==expected_names
                    if case=="flush_cache":
                        policy=work/"repair.cost"
                        policy.write_text("forbid "+fields[0]["field_id"]+"\n")
                        forbidden=analyze("--repair-cost",str(policy))
                        assert forbidden["cegis"]["status"]=="NO_REPAIR_IN_CURRENT_SPACE" and not forbidden["cegis"]["selected"]
                        bounded=analyze("--max-states",str(report["explored_states"]+1))
                        assert not bounded["cegis"]["selected"] and bounded["repair_verification"]["status"]=="UNVERIFIED"
                else:
                    assert report["cegis"]["status"]=="NOT_APPLICABLE" and not report["cegis"]["selected"]
                results[case]=dict(protocol=trace)
                if args.output and case not in CACHE:
                    exe=build/"cache_probe"
                    subprocess.run([args.compiler,"-std=c++11","-pthread","-I"+str(src/"include"),source,"-o",exe],check=True,timeout=120)
                    obs=json.loads(subprocess.check_output([exe],timeout=30))
                    assert all(obs[k]==v for k,v in trace["metrics"].items()),(case,obs,trace["metrics"])
                    results[case]["native"]=obs
                if fails:
                    results[case]["applied"]=apply_selected(src,report)
                    repaired=analyze()
                    assert protocol(repaired)["metrics"]==EXPECTED and not repaired["cegis"]["selected"]
            for path,text in originals.items(): (src/path).write_text(text)
    if args.output:
        args.output.write_text(json.dumps(dict(tool_sha256=sha(args.tool), archive=sha(archive),database=sha(db),runs=results),indent=2)+"\n")
    print("Four cache repairs and lifetime, naming, composition, budget and executor-retention controls passed.")
    return 0


if __name__=="__main__":
    sys.exit(main())

