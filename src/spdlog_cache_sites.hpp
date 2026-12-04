#pragma once

enum class CacheSite { PostLog, Dispatch, Flush, Sink, BackendFlush, MutableLookup, BoardParent, BoardRoot, BoardLookup, BoardLocked, BoardCreate };
enum class CacheStorage { Static, ThreadLocal, Member };
// A negative source denotes the current operation's input (-1) or an empty value (-2).
struct CacheKeyTest {
    std::string literal;
    bool equal;
    CXSourceLocation location;
};
struct CacheTransfer {
    unsigned destination;
    int source;
    CXSourceLocation write;
    std::optional<CacheKeyTest> guard{};
};
struct CacheEffect {
    Cursor declaration;
    CXSourceLocation assignment;
    CacheStorage storage;
    bool strong;
    std::vector<CacheTransfer> transfers{};
};
using CacheEffects=std::map<CacheSite,CacheEffect>;

struct CacheModel {
    explicit CacheModel(const char* label):scope(label) {}
    const char* scope;
    CacheEffects effects;
    struct TypeEdit { size_t offset; std::string original, replacement, file; };
    std::map<std::string,TypeEdit> rewrites;
    struct ProtocolField { Cursor declaration; std::string action; std::vector<TypeEdit> uses; };
    std::map<std::string,ProtocolField> protocol_fields;
    std::string limitation;

    void record_type(Cursor decl,CXFile file,size_t offset,const std::string& original) {
        auto type=clang_getCanonicalType(clang_getCursorType(decl));
        if (type.kind==CXType_ConstantArray) type=clang_getArrayElementType(type);
        if (pointer_kind(type)!="shared_ptr") return;
        auto target=clang_Type_getTemplateArgumentAsType(type,0);
        if (target.kind==CXType_Invalid) throw std::runtime_error("unresolved cache pointee");
        rewrites.emplace(field_id(decl),TypeEdit{offset,original,
            "std::weak_ptr<"+str(clang_getTypeSpelling(target))+">",str(clang_getFileName(file))});
    }
};

#include "cache_ast.hpp"

// Remove only a proven cache declaration / simple assignment at a reviewed
// operation. The remaining file must still match the upstream implementation.
inline uint64_t reviewed_cache_header(CXTranslationUnit tu,CXFile file,const std::string& path,
                                      CacheEffects& effects,Cursor& member,CacheModel* model) {
    size_t size=0;
    auto data=clang_getFileContents(tu,file,&size);
    if (!data) return 0;
    std::string source(data,size);
    std::vector<std::pair<size_t,size_t>> edits;
    auto line_before=[&](const char* anchor,auto inspect) {
        auto at=source.find(anchor);
        if (at==std::string::npos || at==0 || source[at-1]!='\n' || source.find(anchor,at+1)!=std::string::npos) return;
        auto start=source.rfind('\n',at-2)+1;
        std::string line=source.substr(start,at-start-1);
        if (!line.empty() && line.back()=='\r') line.pop_back();
        if (inspect(line,start)) edits.emplace_back(start,at-start);
    };
    auto location=[&](size_t offset){return clang_getLocationForOffset(tu,file,static_cast<unsigned>(offset));};
    if (path=="details/thread_pool.h") {
        line_before("    q_type q_;",[&](const std::string& line,size_t start) {
            static const std::regex pattern(R"(^\s*([\w:<>]+)\s+(\w+)\s*;\s*$)");
            std::smatch m;
            if (!std::regex_match(line,m,pattern)) return false;
            auto field=clang_getCursor(tu,location(start+m.position(2)));
            if (field.kind!=CXCursor_FieldDecl || (pointer_kind(field)!="shared_ptr" && pointer_kind(field)!="weak_ptr")) return false;
            if (model) model->record_type(field,file,start+m.position(1),m[1].str());
            member=field;
            return true;
        });
    }
    auto assignment=[&](CacheSite site,const char* anchor,const char* rhs) {
        line_before(anchor,[&](const std::string& line,size_t start) {
            static const std::regex pattern(R"(^\s*(?:static\s+(?:thread_local\s+)?([\w:<>]+)\s+(\w+)\s*;\s*)?(\w+)\s*=\s*([\w.]+)\s*;\s*$)");
            std::smatch m;
            if (!std::regex_match(line,m,pattern) || m[4].str()!=rhs) return false;
            auto lhs=location(start+m.position(3));
            Cursor decl;
            CacheStorage storage;
            if (m[1].matched) {
                if (m[2]!=m[3]) return false;
                decl=clang_getCursor(tu,location(start+m.position(2)));
                if (decl.kind!=CXCursor_VarDecl || clang_Cursor_getStorageClass(decl)!=CX_SC_Static) return false;
                if (model) model->record_type(decl,file,start+m.position(1),m[1].str());
                storage=clang_getCursorTLSKind(decl)==CXTLS_None?CacheStorage::Static:CacheStorage::ThreadLocal;
            } else {
                decl=clang_getCursorReferenced(clang_getCursor(tu,lhs));
                if (site!=CacheSite::Dispatch || decl.kind!=CXCursor_FieldDecl) return false;
                storage=CacheStorage::Member;
            }
            auto kind=pointer_kind(decl);
            if (name(decl)!=m[3].str() || (kind!="shared_ptr" && kind!="weak_ptr")) return false;
            effects.emplace(site,CacheEffect{decl,lhs,storage,kind=="shared_ptr"});
            return true;
        });
    };
    if (path=="details/thread_pool-inl.h") {
        assignment(CacheSite::PostLog,"    async_msg async_m(std::move(worker_ptr),","worker_ptr");
        assignment(CacheSite::Dispatch,"            incoming_async_msg.worker_ptr->backend_sink_it_","incoming_async_msg.worker_ptr");
    } else if (path=="async_logger-inl.h") {
        assignment(CacheSite::Flush,"std::future<void> future = pool_ptr->post_flush","pool_ptr");
        assignment(CacheSite::Sink,"        if (sink->should_log(msg.level)) {","sink");
    }
    if (path=="async_logger-inl.h")
        read_cache_transfers(tu,file,source,effects,model,edits,false);
    std::sort(edits.rbegin(),edits.rend());
    for (auto [start,length]:edits) source.erase(start,length);
    uint64_t h=14695981039346656037ULL;
    for (size_t i=0;i<source.size();++i) {
        if (source[i]=='\r' && i+1<source.size() && source[i+1]=='\n') continue;
        h=(h^static_cast<unsigned char>(source[i]))*1099511628211ULL;
    }
    return h;
}
