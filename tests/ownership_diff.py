"""Compare generated C++17 ownership programs with spcycle and replay its witnesses."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


@dataclass(frozen=True)
class Case:
    name: str
    setup: str
    condition: str
    result: str = "void"
    returned: str = ""
    smt_only: bool = False

    def source(self):
        # One input creates a cycle, its complement does not. The diagnostic
        # witness must distinguish them even when live_groups is identical.
        return f"""
{self.result} {self.name}(bool invert) {{
    auto b = std::make_shared<Node>();
    WATCH(b);
    {self.setup}
    if ({self.condition}) {{
        if (!invert) b->next = b;
    }} else {{
        if (invert) b->next = b;
    }}
    {self.returned}
}}
"""


HEADER = r"""
#include <initializer_list>
#include <memory>
#include <utility>
struct Node;
using P = std::shared_ptr<Node>;
using W = std::weak_ptr<Node>;
struct Node { P next; W observer; };
#define PAIR auto x = std::make_shared<Node>(); auto y = std::make_shared<Node>()
#define LIMITS int lo = 0; int hi = 1
#define PARAMS P x, P y
void reset_ref(P& x) { x.reset(); }
void reset_copy(P x) { x.reset(); }
bool accept(const P& x) { return true; }
void relay_reset(P& x) { reset_ref(x); }
void reset_and_check(P& x, const P& y, P b) {
    x.reset();
    if (y) b->observer = b;
}
void compare_args(PARAMS, P b) { if (x != y) b->observer = b; }
void observe_arg(P x, W w, P b) {
    x.reset();
    if (!w.expired()) b->observer = b;
}
void observe_ref(const P& x, W w, P b) {
    P copy = x;
    copy.reset();
    if (!w.expired()) b->observer = b;
}
#ifdef NATIVE
#include <cstdio>
W watch;
#define WATCH(x) watch = x
template<class F> void run(const char* name, F fn) {
    std::printf("%s", name);
    for (bool invert : {false, true}) {
        watch.reset();
        fn(invert);
        auto owner = watch.lock();
        std::printf(" %d", !!owner);
        if (owner) owner->next.reset();
    }
    std::puts("");
}
#else
#define WATCH(x)
#endif
"""


def cases():
    init = "auto a = std::make_shared<Node>(); W w = a; "
    yield Case("macro_slots", "PAIR;", "x != y")
    yield Case("macro_formals", "PAIR; compare_args(x,y,b);", "b->observer.expired()")
    yield Case("macro_scalars", "LIMITS;", "lo < hi", smt_only=True)
    for syntax, source in [("copy", "a"), ("move", "std::move(a)"),
                           ("transfer", "P(std::move(a))"), ("lock", "w.lock()"),
                           ("null_alias", "P(a,nullptr)"), ("empty_alias", "P(P(),a.get())")]:
        binding = init + f"P x = {source}; "
        yield Case("source_" + syntax, binding, "a")
        yield Case("address_" + syntax, binding, "x.get() == nullptr")
        yield Case("group_" + syntax, binding + "W q = x; x.reset();", "q.expired()")
        yield Case("owner_" + syntax, binding + "a.reset();", "w.expired()")
        for op, call in [("copy", "reset_copy"), ("ref", "reset_ref")]:
            yield Case(f"arg_{op}_{syntax}", binding + f"{call}(x);", "x")
    for ref, decl in [("value", "P"), ("alias", "P&"), ("const_ref", "const P&")]:
        for kind, store, slot in [("local", "", "a"), ("field", "b->next = a; a.reset();", "b->next"),
                                  ("vector", "std::vector<P> v; v.push_back(std::move(a));", "v.front()"),
                                  ("deque", "std::deque<P> v; v.emplace_back(std::move(a));", "v.back()"),
                                  ("list", "std::list<P> v; v.push_back(std::move(a));", "v.front()"),
                                  ("map", "std::map<int,P> v; v[2] = std::move(a);", "v[2]")]:
            start = init + f"{store} {decl} x = {slot}; "
            yield Case(f"reset_{kind}_{ref}", start + f"{slot}.reset();", "x")
            yield Case(f"move_{kind}_{ref}", start + f"P y = std::move(x); y.reset();", "w.expired()")
            if ref != "const_ref":
                yield Case(f"write_{kind}_{ref}", start + "reset_ref(x);", "w.expired()")
    for kind, expr in [("get", "P(std::move(a)).get() != nullptr"),
                       ("expired", "W(std::move(w)).expired() == false"),
                       ("bool", "!P(std::move(a))"), ("lock", "!!w.lock()")]:
        for form, value in [("plain", expr), ("negated", f"!({expr})")]:
            start = init + f"bool saved = {value}; "
            yield Case(f"snapshot_{kind}_{form}", start + "a.reset();", "saved")
            yield Case(f"effect_{kind}_{form}", start, "w.expired()")
    for sep, token in [("split", "; P"), ("combined", ",")]:
        yield Case("decl_" + sep, init + f"P x = P(std::move(a))->next{token} y = w.lock();", "y")
    for callee in ("observe_arg", "observe_ref"):
        for kind, expr in [("named", "a"), ("move", "P(std::move(a))"),
                           ("member", "P(std::move(a))->next"), ("lock", "w.lock()"),
                           ("nested", "P(P(std::move(a))->next)"),
                           ("alias", "P(P(std::move(a)), nullptr)")]:
            yield Case(callee + "_" + kind, init + f"{callee}({expr}, w, b);", "b->observer.expired()")
    for name, expr in [("local", "r"), ("converted", "b"), ("constructed", "W(b)"),
                       ("moved", "std::move(r)"), ("member", "b->observer")]:
        yield Case("return_weak_" + name, "W r = b; b->observer = b;", "true", "W", f"return {expr};")
    # Both reference targets outlive the call. A reference to an existing
    # shared_ptr does not copy it or contribute a new strong owner.
    for name, result in [("mutable", "P&"), ("const", "const P&")]:
        yield Case("return_ref_" + name, "static P empty;", "true", result,
                   "if (invert) return empty; return b->next;")
    yield from combinations(init)


def combinations(init):
    for tag, expression in [("temporary", "P(std::move(a))"),
                            ("alias", "P(P(std::move(a)),nullptr)"), ("named", "a")]:
        yield Case("full_call_" + tag, init, f"accept({expression}) && w.expired()", smt_only=True)
        yield Case("full_call_after_" + tag, init + f"accept({expression});", "w.expired()", smt_only=True)
    for kind, store, slot in [
        ("local", "", "a"),
        ("member", "b->next = std::move(a);", "b->next"),
        ("element", "std::vector<P> v; v.push_back(std::move(a));", "v[0]"),
        ("key", "std::map<int,P> v; v[7] = std::move(a);", "v.at(7)"),
    ]:
        start = init + store
        yield Case("relay_" + kind, start + f"relay_reset({slot});", "w.expired()")
        yield Case("borrow_" + kind, start + f"reset_and_check({slot},{slot},b);", "b->observer.expired()")
        for view, expression in [("source", slot), ("moved", f"std::move({slot})"),
                                 ("temporary", f"P({slot})"), ("locked", "w.lock()")]:
            body = start + f" const P& r = {expression}; reset_ref({slot});"
            yield Case(f"lifetime_{kind}_{view}", body, "w.expired()")
            yield Case(f"read_{kind}_{view}", body, "r")
    for tag, expression in [("copy", "a"), ("weak", "w"), ("temporary", "P(std::move(a))"),
                            ("moved", "std::move(a)"), ("null", "P(a,nullptr)")]:
        for op, text in [("declare", f"W q = {expression};"), ("assign", f"W q; q = {expression};")]:
            yield Case(f"promote_{tag}_{op}", init + text, "q.lock()")
            yield Case(f"expire_{tag}_{op}", init + text, "q.expired()")
    for kind, value in [("alias", "P(a,nullptr)"), ("copy", "a"), ("move", "std::move(a)")]:
        for tag, copy in [("original", ""), ("copied", "auto other = v;")]:
            start = init + f"std::vector<P> v; v.push_back({value}); {copy} a.reset(); v.clear();"
            yield Case(f"clear_{kind}_{tag}", start, "w.expired()")
        for tag, capture in [("borrow", "&p"), ("own", "p")]:
            start = init + f"P p = {value}; std::function<void()> f = [{capture}]{{}}; a.reset(); p.reset();"
            yield Case(f"callback_{kind}_{tag}", start, "w.expired()")
            yield Case(f"discard_{kind}_{tag}", start + "f = nullptr;", "w.expired()")
    for tag, capture in [("copy", "a"), ("ref", "&a")]:
        start = init + f"std::function<void()> f = [{capture},b]{{ if (a) b->observer=b; }}; a.reset(); f();"
        yield Case("dispatch_" + tag, start, "b->observer.expired()")
    for tag, owner in [("root", "a"), ("empty", "P()"), ("locked", "w.lock()")]:
        for pointer, address in [("source", "a.get()"), ("other", "b.get()"), ("null", "nullptr")]:
            start = init + f"P x({owner},{address}); W q = x;"
            yield Case(f"alias_group_{tag}_{pointer}", start + "a.reset();", "q.expired()")
            yield Case(f"alias_lock_{tag}_{pointer}", start, "q.lock() == b")


def compare(tool, directory, source, case, engine, expected):
    cmd = [tool, "-p", directory, "--entry", case.name, "--constraint-engine", engine,
           "--format", "json", source]
    try:
        data = json.loads(subprocess.check_output(cmd, timeout=30))
        if data["analysis_status"] == "inconclusive":
            return "inconclusive", data["limitation"]
        if data["analysis_status"] != "complete" or not data["boundary_reached"]:
            return "error", "missing complete boundary"
        diagnostics = data["diagnostics"]
        if len(diagnostics) != 1 or diagnostics[0]["ownership"] != "retained" or data["live_groups"] != [0, 1]:
            return "mismatch", (data["live_groups"], [d["ownership"] for d in diagnostics])
        diag = diagnostics[0]
        witness = diag["witness"] if engine == "smt" else {c["parameter"]: c["value"] for c in diag["conditions"]}
        bit = witness.get("invert")
        if type(bit) is not bool or not expected[bit]:
            return "mismatch", f"native={expected}, witness={witness}"
        return "ok", ""
    except (KeyError, subprocess.SubprocessError, ValueError) as exc:
        return "error", str(exc)


def check_return_repairs(tool, root, src, names):
    # A returned observer cannot excuse an unrepaired cycle. Replacing a
    # returned reference with a temporary lock could leave a dangling result.
    candidate = root / "candidate.fields"
    for entry, fields, status in [
        ("return_weak_converted", "", "REJECTED"),
        ("return_weak_converted", "Node::next", "VERIFIED_WITHIN_BOUNDS"),
        ("return_ref_const", "Node::next", "UNVERIFIED"),
    ]:
        if entry not in names:
            continue
        candidate.write_text(fields)
        cmd = [tool, "-p", root, "--entry", entry, "--verify-fields", candidate, "--format", "json", src]
        report = json.loads(subprocess.check_output(cmd, timeout=30))
        proof = report["repair_verification"]
        if report["analysis_status"] != "complete" or proof["status"] != status:
            raise RuntimeError((entry, fields, proof))
        if status == "REJECTED" and not any(f["kind"] == "residual_cycle" for f in proof["counterexamples"]):
            raise RuntimeError(proof)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool", type=Path)
    parser.add_argument("--compiler", default=shutil.which("g++") or "clang++")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--filter", default="", help="select cases by name substring")
    parser.add_argument("--engine", choices=["smt", "interval", "both"], default="both")
    parser.add_argument("--strict", action="store_true", help="also fail on inconclusive cases")
    parser.add_argument("--quick", action="store_true", help="run the regression subset used by CTest")
    args = parser.parse_args()
    selected = [c for c in cases() if args.filter in c.name and not (c.smt_only and args.engine == "interval")]
    if args.quick:
        selected = [c for c in selected if c.name.startswith(("return_", "observe_", "full_call_", "macro_"))]
    if not selected or len({c.name for c in selected}) != len(selected):
        parser.error("expected nonempty, unique cases")
    compiler = shutil.which(args.compiler) or args.compiler
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        src, exe = root / "cases.cpp", root / "native.exe"
        body = "".join(c.source() for c in selected)
        headers = "".join(f"#include <{h}>\n" for h in ("vector", "deque", "list", "map")
                          if f"std::{h}" in body)
        if "std::function" in body:
            headers += "#include <functional>\n"
        calls = "".join(f'    run("{c.name}", {c.name});\n' for c in selected)
        src.write_text(headers + HEADER + body + "\n#ifdef NATIVE\nint main() {\n" + calls + "}\n#endif\n")
        db = [dict(directory=folder, file=str(src), arguments=[compiler, "-std=c++17", "-c", str(src)])]
        (root / "compile_commands.json").write_text(json.dumps(db))
        subprocess.run([compiler, "-std=c++17", "-DNATIVE", src, "-o", exe], check=True, timeout=90)
        lines = subprocess.check_output([exe], text=True, timeout=20).splitlines()
        expected = {name: (int(a), int(b)) for name, a, b in (line.split() for line in lines)}
        if set(expected) != {c.name for c in selected} or any(sum(v) != 1 for v in expected.values()):
            raise RuntimeError(f"invalid native control: {expected}")
        engines = ("smt", "interval") if args.engine == "both" else (args.engine,)
        tasks = [(c, e) for c in selected for e in engines if not c.smt_only or e == "smt"]
        counts = dict(ok=0, mismatch=0, inconclusive=0, error=0)
        with ThreadPoolExecutor(args.jobs) as pool:
            pending = [pool.submit(compare, args.tool.resolve(), root, src, c, e, expected[c.name])
                       for c, e in tasks]
            for (case, engine), job in zip(tasks, pending):
                status, detail = job.result()
                counts[status] += 1
                if status != "ok":
                    print(status, case.name, engine, detail, flush=True)
                    if status in ("error", "mismatch"):
                        print(case.source())
        print(f"{len(selected)} cases, {len(tasks)} analyses: {counts}")
        if "smt" in engines:
            check_return_repairs(args.tool.resolve(), root, src, expected)
        return int(bool(counts["error"] or counts["mismatch"] or (args.strict and counts["inconclusive"])))


if __name__ == "__main__":
    raise SystemExit(main())
