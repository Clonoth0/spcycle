"""Bridge spcycle's ordered feedback pipe to a trusted, independently built native oracle."""
import argparse
import json
import subprocess
import sys


def run_session(command, oracle):
    evidence = []
    final = None
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, encoding="utf-8") as worker:
        try:
            for line in worker.stdout:
                record = json.loads(line)
                if record.get("type") != "replay_request":
                    if final is not None:
                        raise ValueError("duplicate analyzer result")
                    final = record
                    continue
                if final is not None:
                    raise ValueError("request after final result")
                try:
                    receipt = oracle(record)
                    if not isinstance(receipt, dict) or receipt.get("request") != record:
                        raise ValueError("receipt does not match the active entry, edit, and witness")
                    verdict = receipt["verdict"]
                    if verdict in ("confirmed", "mismatch") and not receipt.get("observation"):
                        raise ValueError("missing native observation")
                    reply = {"confirmed": "C", "mismatch": "M", "unknown": "U"}[verdict]
                except (KeyError, ValueError, OSError, subprocess.SubprocessError) as error:
                    receipt = dict(request=record, verdict="unknown", error=str(error))
                    reply = "U"
                evidence.append(receipt)
                try:
                    worker.stdin.write(reply)
                    worker.stdin.flush()
                except BrokenPipeError:
                    pass  # The analyzer's entry deadline may have expired during native execution.
            if worker.wait() != 0 or final is None:
                raise RuntimeError("analyzer terminated without a complete result")
        finally:
            if worker.poll() is None:
                worker.kill()
    final["native_replays"] = evidence
    return final


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--oracle", required=True, help="native replay executable or trusted adapter")
    parser.add_argument("--oracle-arg", action="append", default=[])
    parser.add_argument("--oracle-timeout", type=float, default=20)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    cmd = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not cmd or "--replay-stdio" not in cmd:
        parser.error("pass the analyzer command with --replay-stdio --format json after --")

    def oracle(request):
        p = subprocess.run([args.oracle, *args.oracle_arg], input=json.dumps(request),
                           capture_output=True, text=True, encoding="utf-8",
                           timeout=args.oracle_timeout, check=True)
        return json.loads(p.stdout)

    json.dump(run_session(cmd, oracle), sys.stdout, ensure_ascii=True)
    print()


if __name__ == "__main__":
    main()
