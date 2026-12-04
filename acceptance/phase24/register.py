"""Run before native truth or analyzer evaluation; existing registrations are immutable."""
from freeze import HERE, check, digest, record
from native import PIN

def plan():
    seal=check()
    lines=(HERE/"probe.cpp").read_text().splitlines()
    def locate(start,needle):
        return next(i+1 for i in range(start-1,len(lines)) if needle in lines[i])
    def value(order,before,after,deadline,phase):
        parts=order.split()
        return dict(writes=parts,digits=[before,sum(w.endswith("T") for w in parts),sum(w.endswith("M") for w in parts),
                                        after,deadline,1],destructor=phase,destructions=1)
    self_live=value("2M 1T 1M",0,0,1,"reset_between")
    later_live=value("2M 1M",0,0,1,"reset_between")
    late=value("2M 2T 1M",0,0,0,"cleanup")
    truth={
        "self_strong":[self_live,value("2M 1T 1M",0,1,1,"outer")],
        "self_weak":[self_live,value("2M 1M",1,1,1,"reset_before")],
        "later_strong":[later_live,value("2M 1M",0,1,1,"outer")],
        "later_weak":[later_live,value("2M 1M",1,1,1,"reset_before")],
        "add_strong":[late,late],
        "add_weak":[value("2M 2T 1M",0,0,0,"final_reset"),value("2M 2T 1M",0,0,1,"reset_between")]}
    cases={}
    for entry,expected in truth.items():
        family,strength=entry.split("_")
        start=locate(1,f"int {entry}(")
        mutator=(f"Slot_{entry}" if family=="self" else "CancelAndReenter" if family=="later" else f"Enroll_{entry}")
        handler=locate(1,"struct "+mutator+" {")
        target_site=locate(handler if family=="add" else start,"connect(Slot_"+entry+"{")
        observation=[locate(start,"bool "+key+"=observer.expired();") for key in ("before","after","deadline","clean")]
        cases[entry]=dict(family=family,positive=strength=="strong",violation_input=True,
            flag="release between outer return and deadline" if family=="add" else "release before outer dispatch",
            source="probe.cpp",observations=observation,deadline_line=observation[2 if family=="add" else 0],
            outer_line=locate(start,"    signal();"),inner_line=locate(handler,"(*bus)();"),
            target_connect=target_site,marker_connect=locate(start,"signal.connect(Marker"),
            original=expected,correct=truth[family+"_weak"])
    reg=dict(baseline=digest(HERE/"baseline.json"),analyzer=seal["analyzer_sha256"],
             source=digest(HERE/"probe.cpp"),headers=digest(PIN),inputs=[False,True],repetitions=3,
             files={k:digest(HERE/k) for k in ("native.py","register.py","study.py","score.py")},
             digits=["expired_before_outer","target_writes","marker_writes","expired_after_outer","expired_at_deadline","expired_after_cleanup"],
             encoding="1=outer, 2=inner; M=mandatory peer write, T=target write; >/< delimit reentry, D@phase records the actual destructor",
             cases=cases, scoring=dict(hit="Completed default report confirming the registered deadline, target and drop=true witness.",
                control="Completed, no confirmed violation/selection, both inputs with matching observations and typed write order across dispatch levels.",
                actual="Only verified nonempty solver edits. Apply checked source offsets; rebuild and repeat the whole six-entry matrix. Exact native event stream including destructor must match paired legal control; unchanged entries must match original. Reanalyze repaired entry.",
                unknown="Incomplete analysis, execution failure, or missing decisive evidence. Report explicit misses/false positives separately.",
                denominator="Three positive defects; three legal controls assessed separately. No credit for reference variants or absent proposals."))
    record(HERE/"registration.json",reg)
    return reg
if __name__=="__main__":
    print("registered",len(plan()["cases"]),"entries")
