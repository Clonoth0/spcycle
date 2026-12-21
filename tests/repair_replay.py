"""Compile the two-loop repairs and compare them with all four native inputs."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


SOURCE = b"""#include <memory>
struct Node {
    std::shared_ptr<Node> left;
    std::shared_ptr<Node> right;
};
#define LIMITS int lo = 0; int hi = 1
#ifdef NATIVE
#include <cstdio>
std::weak_ptr<Node> probe;
#endif
void guarded(bool first, bool second) {
    auto p = std::make_shared<Node>();
#ifdef NATIVE
    probe = p;
#endif
    LIMITS;
    if (first) p->left = p;
    if (second && lo < hi) p->right = p;
}
#ifdef NATIVE
int main() {
    for (int i = 0; i < 4; ++i) {
        guarded(i & 1, i & 2);
        auto p = probe.lock();
        std::putchar(p ? '1' : '0');
        if (p) { p->left.reset(); p->right.reset(); }
    }
}
#endif
"""


def check_repairs(tool, compiler):
    if not __debug__:
        raise RuntimeError("Run the regression without Python -O so assertions are enabled")
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        src = work / "guarded.cpp"
        src.write_bytes(SOURCE)
        db = [dict(directory=directory, file=str(src),
                   arguments=[compiler, "-std=c++17", "-c", str(src)])]
        (work / "compile_commands.json").write_text(json.dumps(db))

        def analyze(*options):
            cmd = [tool, "-p", work, "--entry", "guarded", "--format", "json", *options, src]
            return json.loads(subprocess.check_output(cmd, timeout=30))

        def replay(code):
            cpp, exe = work / "replay.cpp", work / "replay.exe"
            cpp.write_bytes(code)
            subprocess.run([compiler, "-std=c++17", "-DNATIVE", cpp, "-o", exe],
                           check=True, timeout=60)
            return subprocess.check_output([exe], timeout=10)

        # Each output bit records survival immediately after one call, before cleanup.
        fields = ("Node::left", "Node::right")
        observed = {}
        for mask, expected in enumerate((b"0111", b"0011", b"0101", b"0000")):
            selected = tuple(f for i, f in enumerate(fields) if mask & (1 << i))
            code = SOURCE
            for field in selected:
                decl = b"std::shared_ptr<Node> " + field.split("::")[1].encode() + b";"
                code = code.replace(decl, decl.replace(b"shared_ptr", b"weak_ptr"))
            live = observed[selected] = replay(code)
            assert live == expected, (selected, live)
            candidate = work / "candidate.fields"
            candidate.write_text("".join(f + "\n" for f in selected))
            report = analyze("--verify-fields", candidate)
            assert report["analysis_status"] == "complete" and report["boundary_reached"], report
            proof = report["repair_verification"]
            if b"1" in live:
                assert proof["status"] == "REJECTED", proof
                # A surviving self-loop also violates the inferred local_exit deadline.
                assert any(f["kind"] == "residual_cycle" for f in proof["counterexamples"]), proof
                for failure in proof["counterexamples"]:
                    assert failure["kind"] in ("residual_cycle", "release_by"), failure
                    witness = failure["witness"]
                    index = int(witness["first"]) + 2 * int(witness["second"])
                    assert live[index:index+1] == b"1", (failure, live)
            else:
                assert proof["status"] == "VERIFIED_WITHIN_BOUNDS", proof

        report = analyze("--repair", "maxsmt", "--verify-repair")
        assert report["analysis_status"] == "complete" and report["boundary_reached"], report
        proof = report["repair_verification"]
        assert proof["selected"] == report["joint_repair"]["selected"], report
        names = {f["field_id"]: f["field"] for f in report["joint_repair"]["fields"]}
        selected = tuple(sorted(names[key] for key in proof["selected"]))
        assert proof["status"] == "VERIFIED_WITHIN_BOUNDS" and observed[selected] == b"0000", report

        reset = analyze("--repair", "exit-reset")
        assert reset["status"] == "VERIFIED_WITHIN_BOUNDS", reset
        edit, = reset["edits"]
        pos = edit["byte_offset"]
        assert Path(edit["file"]).resolve() == src and edit["old"] == "" and SOURCE[pos:pos+1] == b"}", edit
        assert replay(SOURCE[:pos] + edit["new"].encode() + SOURCE[pos:]) == b"0000", reset

        limited = analyze("--repair", "exit-reset", "--max-states", "1")
        assert limited["status"] == "UNVERIFIED" and not limited["edits"], limited
        limited = analyze("--repair", "maxsmt", "--verify-repair", "--max-states", "1")
        assert limited["analysis_status"] == "inconclusive" and "max_states" in limited["cutoffs"], limited
        assert limited["repair_verification"]["status"] == "UNVERIFIED", limited


if __name__ == "__main__":
    check_repairs(Path(sys.argv[1]).resolve(), shutil.which("g++") or "clang++")
    print("All four field subsets and the exit patch passed on all four inputs.")
