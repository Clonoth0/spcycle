"""Generic compile-and-run native oracle for cegis_replay.py (Windows & Linux).

Usage modes:
1. Initialize a single-file compile_commands.json for standalone C++ probes:
   python -B demo/compile_oracle.py --init-db <dir> <source.cpp> [include:DIR ...] [define:MACRO ...]

2. Act as --oracle for cegis_replay.py (reads replay_request JSON on stdin):
   python -B cegis_replay.py --oracle python \
     --oracle-arg demo/compile_oracle.py --oracle-arg <source.cpp> \
     [--oracle-arg define:MACRO] [--oracle-arg include:DIR] \
     [--oracle-arg target:CONTRACT=INDEX] [--oracle-arg arg:PARAM] -- \
     <spcycle> -p <dir> --entry <fn> --format json --repair maxsmt-cegis --replay-stdio ...

   - With `target:CONTRACT=INDEX`, compares integer token INDEX of stdout
     (confirms failure when original == 1 and candidate == 0).
   - Without `target:...`, compares process exit codes
     (confirms failure when original exits 0 and candidate exits non-zero).
"""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


def find_compiler(custom):
    for candidate in ([custom] if custom else [os.environ.get("CXX"), "g++", "clang++"]):
        if not candidate:
            continue
        resolved = shutil.which(candidate) or (candidate if Path(candidate).is_file() else None)
        if resolved:
            return str(Path(resolved).resolve())
    raise FileNotFoundError("No C++17 compiler (g++ or clang++) found on PATH; pass compiler:PATH")


def parse_specs(tokens):
    compiler = None
    flags = ["-std=c++17"]
    targets = {}
    arg_order = []
    for token in tokens:
        kind, sep, value = token.partition(":")
        if not sep:
            raise ValueError(f"Expected key:value spec, got {token!r}")
        if kind == "compiler":
            compiler = value
        elif kind == "define":
            flags.append("-D" + value)
        elif kind == "include":
            flags.append("-I" + str(Path(value).resolve()))
        elif kind == "target":
            name, eq, idx = value.partition("=")
            if not eq:
                raise ValueError(f"Expected target:CONTRACT=INDEX, got {token!r}")
            targets[name] = int(idx)
        elif kind == "arg":
            arg_order.append(value)
        else:
            raise ValueError(f"Unknown oracle spec {token!r}")
    return find_compiler(compiler), flags, targets, arg_order


def weaken_source(text, fields):
    for key in fields:
        owner, sep, field = key.rpartition("::")
        if not sep:
            raise ValueError(f"Expected Owner::field, got {key!r}")
        pattern = re.compile(
            r"(\b(?:struct|class)\s+" + re.escape(owner) + r"\b[^{]*\{[^{}]*?)"
            r"\bstd::shared_ptr<(\w+)>\s+" + re.escape(field) + r"\s*;",
            re.S,
        )
        updated, count = pattern.subn(r"\1std::weak_ptr<\2> " + field + ";", text, count=1)
        if count != 1:
            raise ValueError(f"Could not locate unique shared_ptr declaration for {key}")
        # Adapt direct `auto var = ptr->field;` copies to `.lock()` for compilation.
        updated = re.sub(
            r"(\bauto\s+\w+\s*=\s*[\w.>-]+->" + re.escape(field) + r")\s*;",
            r"\1.lock();",
            updated,
        )
        text = updated
    return text


def format_args(witness, order):
    keys = order if order else sorted(witness)
    out = []
    for k in keys:
        if k not in witness:
            continue
        v = witness[k]
        out.append(str(int(v)) if isinstance(v, bool) else str(v))
    return out


def init_db(argv):
    if len(argv) < 2:
        raise SystemExit("Usage: compile_oracle.py --init-db <dir> <source.cpp> [specs...]")
    out_dir = Path(argv[0]).resolve()
    source = Path(argv[1]).resolve(strict=True)
    compiler, flags, _, _ = parse_specs(argv[2:])
    out_dir.mkdir(parents=True, exist_ok=True)
    db = [dict(directory=str(out_dir), file=str(source),
               arguments=[compiler, *flags, "-c", str(source)])]
    (out_dir / "compile_commands.json").write_text(json.dumps(db, indent=2) + "\n", encoding="utf-8")


def run_oracle(argv):
    if not argv:
        raise SystemExit("Usage: compile_oracle.py <source.cpp> [specs...]")
    source = Path(argv[0]).resolve(strict=True)
    compiler, flags, targets, arg_order = parse_specs(argv[1:])
    request = json.load(sys.stdin)
    original_text = source.read_text(encoding="utf-8")
    candidate_text = weaken_source(original_text, request["fields"])
    failure = request["counterexample"]
    cli_args = format_args(failure.get("witness", {}), arg_order)
    if not cli_args and any(f.startswith("-DM5_NATIVE") for f in flags):
        cli_args = ["1"]
    exe_suffix = ".exe" if os.name == "nt" else ""
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        runs = {}
        for label, code in (("original", original_text), ("candidate", candidate_text)):
            cpp = work / f"{label}.cpp"
            exe = work / f"{label}{exe_suffix}"
            cpp.write_text(code, encoding="utf-8")
            subprocess.run([compiler, *flags, str(cpp), "-o", str(exe)],
                           check=True, capture_output=True, text=True, timeout=30)
            proc = subprocess.run([str(exe), *cli_args],
                                  capture_output=True, text=True, timeout=10)
            runs[label] = dict(returncode=proc.returncode, stdout=proc.stdout.strip())
    contract = failure.get("contract", "")
    if targets:
        if contract not in targets:
            json.dump({"request": request, "verdict": "unknown"}, sys.stdout)
            return
        idx = targets[contract]
        orig_tokens = [int(x) for x in runs["original"]["stdout"].split()]
        cand_tokens = [int(x) for x in runs["candidate"]["stdout"].split()]
        confirmed = (runs["original"]["returncode"] == 0 and runs["candidate"]["returncode"] == 0
                     and orig_tokens[idx] == 1 and cand_tokens[idx] == 0)
        obs = dict(original=orig_tokens, candidate=cand_tokens, args=cli_args, target_index=idx)
    else:
        confirmed = runs["original"]["returncode"] == 0 and runs["candidate"]["returncode"] != 0
        obs = dict(original=runs["original"], candidate=runs["candidate"], args=cli_args)
    json.dump({"request": request, "verdict": "confirmed" if confirmed else "mismatch",
               "observation": obs}, sys.stdout)


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--init-db":
        init_db(sys.argv[2:])
    else:
        run_oracle(sys.argv[1:])
