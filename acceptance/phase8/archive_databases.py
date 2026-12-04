"""Recreate the two temporary Linux compile databases and publish byte-identical copies."""
import hashlib
import json
import subprocess
import tarfile
import tempfile
from pathlib import Path

from injections import ARCH, HERE, ROOT, sha, probe_spd


def main():
    for project, archive in ARCH.items():
        result = json.loads((HERE/f"injections-{project}.json").read_text())
        archive = ROOT/"build-acceptance"/archive
        assert sha(archive)==result["archive"]
        db_command = result["compile_command"]
        old = Path(db_command["directory"]).parent
        with tempfile.TemporaryDirectory(prefix=f"phase8-db-{project}-") as tmp:
            base = Path(tmp)
            src = base/Path(db_command["file"]).parent.name
            with tarfile.open(archive) as tar:
                tar.extractall(base,filter="data")
            probe = (HERE/"bt_injection_probe.cpp").read_text() if project=="bt" else probe_spd()
            (src/"final_probe.cpp").write_text(probe)
            target = "behaviortree_cpp" if project=="bt" else "spdlog::spdlog_header_only"
            with (src/"CMakeLists.txt").open("a") as cm:
                cm.write(f"\nadd_executable(final_probe final_probe.cpp)\ntarget_link_libraries(final_probe PRIVATE {target})\n")
            options = (["-DBTCPP_GROOT_INTERFACE=OFF","-DBTCPP_SQLITE_LOGGING=OFF","-DBTCPP_UNIT_TESTS=OFF",
                        "-DBTCPP_BUILD_TOOLS=OFF","-DBTCPP_EXAMPLES=OFF"] if project=="bt" else ["-DSPDLOG_BUILD_EXAMPLE=OFF"])
            subprocess.run(["cmake","-S",src,"-B",base/"build","-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                            "-DCMAKE_BUILD_TYPE=Release","-DCMAKE_CXX_FLAGS_RELEASE=-O0 -g0",*options],
                           capture_output=True,check=True,timeout=90)
            data=(base/"build/compile_commands.json").read_bytes().replace(bytes(base),bytes(old))
            assert hashlib.sha256(data).hexdigest()==result["database_sha256"]
            (HERE/f"compile_commands-{project}.json").write_bytes(data)
            print(project,len(json.loads(data)),result["database_sha256"])


if __name__=="__main__":
    main()
