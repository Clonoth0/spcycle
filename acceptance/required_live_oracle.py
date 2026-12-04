"""Native live_before oracle for the frozen required_live example."""
import argparse
import json
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original")
    parser.add_argument("weak_a")
    args = parser.parse_args()
    request = json.load(sys.stdin)
    reply = {"request": request, "verdict": "unknown"}
    failure = request["counterexample"]
    bit = failure["witness"].get("drop")
    if (request["entry"] == "required_live" and request["fields"] == ["Node::a"] and
            failure["contract"] == "target_required" and failure["kind"] == "live_before" and
            failure["line"] == 98 and isinstance(bit, bool)):
        observations = {}
        for label, exe in [("original", args.original), ("weak_a", args.weak_a)]:
            raw = subprocess.check_output([exe, "required_live", str(int(bit))], text=True, timeout=8)
            result, events, live, destroyed, at_access = map(int, raw.split())
            observations[label] = dict(result=result, events=events, exit_live=live,
                                       destroyed=destroyed, alive_at_access=at_access)
        confirmed = observations["original"]["alive_at_access"] == 1 and observations["weak_a"]["alive_at_access"] == 0
        reply.update(verdict="confirmed" if confirmed else "mismatch", observation=observations)
    json.dump(reply, sys.stdout)


if __name__ == "__main__":
    main()
