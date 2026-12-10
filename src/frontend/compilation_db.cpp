#include "frontend/compilation_db.hpp"
#include "core/cursor.hpp"
#include <clang-c/CXCompilationDatabase.h>
#include <filesystem>
#include <stdexcept>

namespace fs = std::filesystem;
std::vector<std::string> flags(const std::string& dir, const std::string& file) {
    CXCompilationDatabase_Error error;
    auto db = clang_CompilationDatabase_fromDirectory(dir.c_str(), &error);
    if (!db) throw std::runtime_error("cannot open compile_commands.json");
    auto cmds = clang_CompilationDatabase_getCompileCommands(db,file.c_str());
    if (!clang_CompileCommands_getSize(cmds)) {
        clang_CompileCommands_dispose(cmds);
        clang_CompilationDatabase_dispose(db);
        throw std::runtime_error("no compile command for source");
    }
    auto cmd = clang_CompileCommands_getCommand(cmds,0);
    std::string cwd = str(clang_CompileCommand_getDirectory(cmd));
    std::vector<std::string> args{"-working-directory", cwd};
#ifdef __MINGW32__
    args.push_back("--target=x86_64-w64-windows-gnu");
#ifdef SPCYCLE_CLANG_RESOURCE_DIR
    args.push_back("-resource-dir=" SPCYCLE_CLANG_RESOURCE_DIR);
#endif
#endif
    for (unsigned i=1; i<clang_CompileCommand_getNumArgs(cmd); ++i) {
        auto arg = str(clang_CompileCommand_getArg(cmd,i));
        if (arg == "-o") { ++i; continue; }
        if (arg == "-c") continue;
        std::error_code ec;
        if (fs::equivalent(fs::u8path(cwd)/fs::u8path(arg), fs::u8path(file), ec)) continue;
        args.push_back(arg);
    }
    clang_CompileCommands_dispose(cmds);
    clang_CompilationDatabase_dispose(db);
    return args;
}
