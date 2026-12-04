"""Publish the six cases, release sites, full native oracle and scoring rules before evaluation."""
from freeze import HERE, PREV, check, digest, read, record

METRICS = ["expired_before_first","current_writes","expired_after_first","expired_before_second",
           "next_writes","expired_after_second","expired_after_cleanup","destructor_phase","destructions"]

def plan():
    seal = check()
    unit = HERE/"probe.cpp"
    lines = unit.read_text(encoding="utf8").splitlines()
    # In every pair the weak implementation is registered independently as a legal control.
    live_first = [0,1,0,1,0,1,1,3,1]
    skip_later = [0,0,0,1,0,1,1,3,1]
    late = [0,0,0,0,1,0,1,6,1]
    native = {
        "self_strong":[live_first,[0,1,1,1,0,1,1,2,1]],
        "self_weak":[live_first,[1,0,1,1,0,1,1,1,1]],
        "later_strong":[[0,1,0,0,1,0,1,6,1],skip_later],
        "later_weak":[live_first,skip_later],
        "add_strong":[late,late],
        "add_weak":[[0,0,0,0,1,0,1,5,1],skip_later],
    }
    flags = dict(self="release external owner before current dispatch",
                 later="first callback disconnects later connection",
                 add="release external owner between current and next dispatch")
    cases = {}
    for entry,values in native.items():
        family,variant = entry.split("_")
        start = lines.index(f"int {entry}(bool flag) {{")
        end = lines.index("}",start)
        deadline = "before_first" if family=="self" else "before_second"
        def line(text):
            return start+1+next(i for i,l in enumerate(lines[start:end]) if l.strip()==text)
        cases[entry] = dict(family=family, positive=variant=="strong", flag_meaning=flags[family],
            violation_flag=family!="later", deadline=deadline,
            line=line(f"bool {deadline} = observer.expired();"), source="probe.cpp",
            dispatch_lines=[i+1 for i in range(start,end) if lines[i].strip()=="signal();"],
            original=values,correct=native[family+"_weak"])
    reg=dict(baseline=digest(HERE/"baseline.json"),analyzer=seal["analyzer_sha256"],source=digest(unit),
             boost_headers_truth=digest(PREV.parent/"phase20/signals-truth.json"),compiler="g++",
             arguments=["-std=c++17","-pthread"],inputs=[False,True],repetitions=3,
             metrics=METRICS,phase={"1":"before current dispatch","2":"current dispatch","3":"between dispatches",
             "4":"next dispatch","5":"final external reset","6":"disconnect all","7":"scope exit"},
             cases=cases, scoring=dict(
                 hit="Completed default report, confirmed registered expiration site and violating flag. All three positives in denominator.",
                 legal="Completed report, both inputs satisfy the registered release observation for the violating flag of the paired positive; observed current/next deliveries agree at the two dispatch lines, no confirmed violation or selection.",
                 repair="Use only nonempty verified solver selections and their source edits. Rebuild and replay all cases for both flags, three independent processes per input, plain and destructor-traced. Only targeted row changes to its registered correct matrix; all others match original. Reanalyze changed entry.",
                 unknown="Incomplete/failed analysis, or insufficient evidence for the decisive registered observation or control trace. A completed contradictory verdict is recorded as a miss or false positive.",
                 scope="Three positive defects and three legal weak controls. A reference control is not a tool repair."))
    record(HERE/"registration.json",reg)
    return reg

if __name__=="__main__":
    print("registered",len(plan()["cases"]),"entries")
