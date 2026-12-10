"""Linux incremental build experiment. Compare identical source in split and single-TU builds."""
import argparse
import json
from pathlib import Path
import shutil
import statistics
import subprocess
import tempfile
import time

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument("output",type=Path)
parser.add_argument("--build-cache",type=Path,help="Copy compiler, Clang/Z3 paths and compilation flags from an existing CMakeCache.txt")
parser.add_argument("cmake_args",nargs=argparse.REMAINDER,help="CMake options after --")
args=parser.parse_args()
opts=args.cmake_args[1:] if args.cmake_args[:1]==["--"] else args.cmake_args
if args.build_cache:
    keep={"CMAKE_CXX_COMPILER","CMAKE_CXX_FLAGS","CMAKE_BUILD_TYPE","CLANG_INCLUDE","CLANG_LIBRARY","Z3_INCLUDE","Z3_LIBRARY"}
    for line in args.build_cache.read_text().splitlines():
        key,sep,rest=line.partition(":")
        if sep and key in keep:
            opts.append("-D"+key+"="+rest.split("=",1)[1])
root=Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as d:
    work=Path(d)
    timings={}
    for mode in ("monolithic","split"):
        src=work/mode
        shutil.copytree(root/"src",src/"src")
        cm=(root/"CMakeLists.txt").read_text()
        if mode=="monolithic":
            # One TU includes exactly the production sources used by this revision.
            units=sorted((src/"src").rglob("*.cpp"))
            (src/"all.cpp").write_text("\n".join(f'#include "{u.relative_to(src).as_posix()}"' for u in units)+"\n")
            start=cm.index("add_library(spcycle_core STATIC")
            end=cm.index("include(CTest)",start)
            cm=cm[:start]+'''add_executable(spcycle all.cpp)
target_include_directories(spcycle PRIVATE src "${CLANG_INCLUDE}" "${Z3_INCLUDE}")
target_link_libraries(spcycle PRIVATE "${CLANG_LIBRARY}" "${Z3_LIBRARY}")
'''+cm[end:]
        (src/"CMakeLists.txt").write_text(cm)
        out=src/"build"
        subprocess.run(["cmake","-S",src,"-B",out,"-DBUILD_TESTING=OFF",*opts],check=True,stdout=subprocess.DEVNULL)
        def build():
            start=time.perf_counter()
            subprocess.run(["cmake","--build",out,"--target","spcycle","-j2"],check=True,stdout=subprocess.DEVNULL)
            return time.perf_counter()-start
        build()
        target=src/"src/cli/main.cpp"
        samples=[]
        for _ in range(3):
            target.touch()
            samples.append(round(build(),3))
        timings[mode]=samples
    reduction=1-statistics.median(timings["split"])/statistics.median(timings["monolithic"])
    result=dict(operation="touch src/cli/main.cpp and rebuild executable",samples_s=timings,
                reduction=reduction, compiler=subprocess.check_output(["c++","-dumpfullversion"],text=True).strip(),
                cmake_args=opts)
    args.output.write_text(json.dumps(result,indent=2)+"\n")
    print(result)
