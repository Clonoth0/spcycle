#include "summaries/library_summary.hpp"
#include "vendor/nlohmann/json.hpp"
#include <fstream>
#include <algorithm>
#include <regex>

namespace {
std::string full_name(Cursor decl) {
    std::string result=name(decl);
    for (auto p=clang_getCursorSemanticParent(decl); !clang_Cursor_isNull(p) && p.kind!=CXCursor_TranslationUnit;
         p=clang_getCursorSemanticParent(p))
        if (!name(p).empty()) result=name(p)+"::"+result;
    return result;
}
}
LibrarySummaries::LibrarySummaries(const std::filesystem::path& path) {
    namespace fs=std::filesystem;
    std::vector<fs::path> files;
    if (fs::is_directory(path)) {
        for (const auto& f:fs::directory_iterator(path))
            if (f.is_regular_file() && f.path().extension()==".json") files.push_back(f.path());
        std::sort(files.begin(),files.end());
    } else files.push_back(path);
    if (files.empty()) throw std::runtime_error("empty library summary directory");
    for (const auto& f:files) {
        std::ifstream input(f);
        if (!input) throw std::runtime_error("cannot open library summary "+f.string());
        auto rows=nlohmann::json::parse(input);
        if (rows.is_object()) rows=nlohmann::json::array({rows});
        if (!rows.is_array() || rows.empty()) throw std::runtime_error("expected nonempty library summary array");
        for (const auto& row:rows) {
            const auto& match=row.at("match");
            std::string method=match.at("qualified_name");
            const auto sep=method.rfind("::");
            const auto& effects=row.at("effects");
            if (row.size()!=2 || match.size()!=1 || sep==std::string::npos || !effects.is_array() || effects.size()!=1)
                throw std::runtime_error("expected a qualified method and one callback effect");
            const auto& e=effects.at(0);
            std::string op=e.at("op"),slot=e.at("slot");
            if (!std::regex_match(slot,std::regex("this\\.[a-zA-Z_][a-zA-Z_0-9]*")))
                throw std::runtime_error("invalid receiver slot "+slot);
            CallbackEffect action{CallbackEffect::Clear,slot};
            if (op=="replace" && e.size()==3 && e.at("value")=="arg0") action.operation=CallbackEffect::Replace;
            else if (op=="container_push" && e.size()==3 && e.at("value")=="arg0") action.operation=CallbackEffect::Append;
            else if (op=="invoke_all" && e.size()==2) action.operation=CallbackEffect::InvokeAll;
            else if (op=="pop_front" && e.size()==2) action.operation=CallbackEffect::PopFront;
            else if (op=="invoke_if_present" && e.size()==2) action.operation=CallbackEffect::Invoke;
            else if (op!="clear" || e.size()!=2) throw std::runtime_error("unsupported callback effect "+op);
            if (!methods.emplace(method,action).second) throw std::runtime_error("duplicate summary "+method);
            receivers.insert(method.substr(0,sep));
        }
    }
}
bool LibrarySummaries::receiver(CXType t) const {
    return receivers.count(full_name(clang_getTypeDeclaration(clang_getCanonicalType(t))))!=0;
}
const CallbackEffect* LibrarySummaries::lookup(Cursor method) const {
    if (method.kind!=CXCursor_CXXMethod) return nullptr;
    auto it=methods.find(full_name(method));
    if (it==methods.end()) return nullptr;
    bool install=it->second.operation==CallbackEffect::Replace || it->second.operation==CallbackEffect::Append;
    if (clang_CXXMethod_isStatic(method) || clang_Cursor_isVariadic(method) ||
        clang_getCursorResultType(method).kind!=CXType_Void || clang_Cursor_getNumArguments(method)!=(install?1:0))
        throw std::runtime_error("library summary does not cover this overload");
    if (install) {
        auto type=clang_getCanonicalType(clang_getCursorType(clang_Cursor_getArgument(method,0)));
        if (type.kind==CXType_LValueReference && clang_isConstQualifiedType(clang_getPointeeType(type)))
            type=clang_getCanonicalType(clang_getPointeeType(type));
        auto sig=clang_Type_getTemplateArgumentAsType(type,0);
        if (pointer_kind(type)!="function" || sig.kind!=CXType_FunctionProto ||
            clang_getNumArgTypes(sig)!=0 || clang_getResultType(sig).kind!=CXType_Void)
            throw std::runtime_error("library summary requires std::function<void()>");
    }
    return &it->second;
}
