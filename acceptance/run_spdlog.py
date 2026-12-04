"""Compile actual spdlog v1.14.1 and two single-edge alternatives from a pinned archive."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tarfile
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("archive", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("--cegis-tool", type=Path, help="also analyze the upstream CMake database and a restored pool")
parser.add_argument("--cxx", default="g++")
args = parser.parse_args()
digest = hashlib.sha256(args.archive.read_bytes()).hexdigest()
if digest != "1586508029a7d0670dfcb2d97575dcdc242d3868a259742b69f100801ab4e16b":
    raise ValueError("Expected spdlog v1.14.1 codeload archive")
source = Path(__file__).with_name("spdlog_lifetime.cpp")
records = {}
static_runs = []
databases = {}
tool = args.cegis_tool.resolve() if args.cegis_tool else None

def analyze(db, src, entry, variant):
    commands = json.loads((db / "compile_commands.json").read_text())
    command, = [c for c in commands if Path(c["file"]).resolve() == src.resolve()]
    result = subprocess.run([str(tool), "-p", str(db), "--entry", entry, "--format", "json",
                             "--constraint-engine", "smt", "--repair", "maxsmt-cegis", str(src)],
                            capture_output=True, text=True, timeout=90, check=True)
    static_runs.append(dict(variant=variant, entry=entry, command=command, diagnostic=json.loads(result.stdout)))

with tempfile.TemporaryDirectory() as tmp:
    for variant in (("strong_pool", "upstream", "weak_worker", "restored_pool") if tool else ("strong_pool", "upstream", "weak_worker")):
        build = Path(tmp) / variant
        upstream = build / "spdlog-1.14.1"
        include = (upstream if tool else build) / "include"
        with tarfile.open(args.archive) as archive:
            if tool:
                archive.extractall(build, filter="data")
            else:
                for member in archive:
                    prefix = "spdlog-1.14.1/include/"
                    if member.isfile() and member.name.startswith(prefix):
                        path = include / member.name[len(prefix):]
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_bytes(archive.extractfile(member).read())

        def edit(file, before, after, count=1):
            path = include / "spdlog" / file
            code = path.read_text(encoding="utf-8")
            if code.count(before) != count:
                raise ValueError((file, before))
            path.write_text(code.replace(before, after), encoding="utf-8")

        logger_headers = [include / "spdlog/async_logger.h", include / "spdlog/async_logger-inl.h"]
        original_bytes = [h.read_bytes() for h in logger_headers]
        if variant != "upstream":
            edit("async_logger.h", "std::weak_ptr<details::thread_pool> thread_pool_;",
                 "std::shared_ptr<details::thread_pool> thread_pool_;")
            edit("async_logger-inl.h", "thread_pool_.lock()", "thread_pool_", 2)
        if variant == "weak_worker":
            edit("details/thread_pool.h", "async_logger_ptr worker_ptr;",
                 "std::weak_ptr<async_logger> worker_ptr;")
            edit("details/thread_pool-inl.h", "incoming_async_msg.worker_ptr->",
                 "if (auto worker = incoming_async_msg.worker_ptr.lock()) worker->", 2)
        if variant == "restored_pool":
            edit("async_logger.h", "std::shared_ptr<details::thread_pool> thread_pool_;",
                 "std::weak_ptr<details::thread_pool> thread_pool_;")
            edit("async_logger-inl.h", "auto pool_ptr = thread_pool_", "auto pool_ptr = thread_pool_.lock()", 2)
            if [h.read_bytes() for h in logger_headers] != original_bytes:
                raise ValueError("restored logger differs from upstream")
        exe = build / "probe.exe"
        if tool:
            db = build / "cmake"
            with (upstream / "CMakeLists.txt").open("a") as cmake:
                cmake.write(f'\nadd_executable(phase7_probe "{source.as_posix()}")\n'
                            'target_link_libraries(phase7_probe PRIVATE spdlog::spdlog_header_only)\n')
            subprocess.run(["cmake", "-S", upstream, "-B", db, "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                            "-DSPDLOG_BUILD_EXAMPLE=ON", "-DCMAKE_BUILD_TYPE=Release",
                            "-DCMAKE_CXX_FLAGS_RELEASE=-O0 -g0"], check=True, stdout=subprocess.DEVNULL)
            subprocess.run(["cmake", "--build", db, "--target", "phase7_probe", "--parallel", "4"],
                           check=True, stdout=subprocess.DEVNULL)
            exe = db / "phase7_probe"
            analyze(db, source, "main", variant)
            if variant == "upstream":
                analyze(db, upstream / "example/example.cpp", "main", "upstream_example")
            databases[variant] = dict(entries=len(json.loads((db / "compile_commands.json").read_text())),
                sha256=hashlib.sha256((db / "compile_commands.json").read_bytes()).hexdigest())
        else:
            subprocess.run([args.cxx, "-std=c++17", "-pthread", "-I", str(include),
                            str(source), "-o", str(exe)], check=True)
        result = json.loads(subprocess.check_output([str(exe)], timeout=30))
        weak_pool, strong_worker = int(variant in ("upstream", "restored_pool")), int(variant != "weak_worker")
        expected = dict(pool_expired_at_release=weak_pool, worker_stopped_at_release=weak_pool,
                        worker_stopped_final=1, accepted=1, late=1-weak_pool,
                        shutdown_errors=weak_pool, queued_logger_alive=strong_worker,
                        queued_delivered=strong_worker, queued_logger_expired_final=1)
        if result != expected:
            raise ValueError((variant, result, expected))
        records[variant] = result
    if tool:
        from phase7_protocols import check_protocol
        def run_native(variant):
            return json.loads(subprocess.check_output([Path(tmp)/variant/"cmake"/"phase7_probe"], timeout=30))
        protocol = check_protocol("spdlog", tool, run_native)
        model = source.with_name("b_cases.cpp")
        db = Path(tmp) / "model"
        db.mkdir()
        (db / "compile_commands.json").write_text(json.dumps([dict(directory=str(db), file=str(model),
            arguments=[args.cxx, "-std=c++17", "-c", str(model)])]))
        analyze(db, model, "spdlog_pending", "reduced_protocol")
report = dict(tag="v1.14.1", sha256=digest, runs=records)
if tool:
    report.update(analyzer_sha256=hashlib.sha256(tool.read_bytes()).hexdigest(),
                  databases=databases, static_runs=static_runs, protocol=protocol)
args.output.write_text(json.dumps(report, indent=2)+"\n")
print(json.dumps(records))
