#pragma once
#include "spdlog_cache_sites.hpp"

// An opt-in, audited single-worker schedule. Fingerprints delimit the code
// summarized, never the outcome: the AST field types determine the strong edges.
inline uint64_t schedule_tokens(CXTranslationUnit tu,CXFile file,const std::set<unsigned>& optional_flushes={},bool board_operands=false) {
    size_t size=0;
    clang_getFileContents(tu,file,&size);
    auto range=clang_getRange(clang_getLocationForOffset(tu,file,0),clang_getLocationForOffset(tu,file,size));
    CXToken* tokens=nullptr;
    unsigned n=0;
    clang_tokenize(tu,range,&tokens,&n);
    uint64_t hash=14695981039346656037ULL;
    std::string previous,prior;
    for (unsigned i=0;i<n;++i) if (clang_getTokenKind(tokens[i])!=CXToken_Comment) {
        if (!optional_flushes.empty()) {
            unsigned offset=0;
            clang_getExpansionLocation(clang_getTokenLocation(tu,tokens[i]),nullptr,nullptr,nullptr,&offset);
            if (optional_flushes.count(offset)) {
                const char* spellings[]={"logger","->","flush","(",")",";"};
                unsigned j=i;
                bool match=true;
                for (const char* spelling:spellings) {
                    while (j<n && clang_getTokenKind(tokens[j])==CXToken_Comment) ++j;
                    if (j==n || str(clang_getTokenSpelling(tu,tokens[j++]))!=spelling) { match=false; break; }
                }
                if (match) { i=j-1; continue; }
            }
        }
        auto token=str(clang_getTokenSpelling(tu,tokens[i]));
        if (board_operands) {
            // Recognition ignores the chosen comparator board and the local
            // lock key. The executor evaluates their original AST operands.
            if (previous=="!=" && (token=="child" || token=="middle")) token="parent";
            if (prior=="getAnyLocked" && previous=="(" && token.size()>2 &&
                token.front()=='"' && token.back()=='"' && token.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_",1)==token.size()-1) token="\"work\"";
            prior=previous;
            previous=token;
        }
        for (unsigned char ch:token) hash=(hash^ch)*1099511628211ULL;
        hash*=1099511628211ULL; // delimiter, including after the last token
    }
    clang_disposeTokens(tu,tokens,n);
    return hash;
}

inline bool synchronized_reset(Cursor entry,unsigned through) {
    unsigned statements=0;
    bool matched=false;
    for (auto body:children(entry)) if (body.kind==CXCursor_CompoundStmt) for (auto stmt:children(body)) {
        unsigned end;
        clang_getExpansionLocation(clang_getRangeEnd(clang_getCursorExtent(stmt)),nullptr,&end,nullptr,nullptr);
        if (end!=through) continue;
        ++statements;
        if (stmt.kind!=CXCursor_CallExpr || name(clang_getCursorReferenced(stmt))!="reset") continue;
        auto refs=[&](auto& self,Cursor c)->void {
            if (c.kind==CXCursor_DeclRefExpr && (name(c)=="pool" || name(c)=="sender")) matched=true;
            for (auto child:children(c)) self(self,child);
        };
        refs(refs,stmt);
    }
    return statements==1 && matched;
}

// Ignore optional top-level logger flushes only for recognizing the entry.
// Each such call still goes through the normal CFG and queue transfers.
inline bool reviewed_spdlog_entry(Cursor entry,bool exact) {
    if (name(entry)!="main") return false;
    auto tu=clang_Cursor_getTranslationUnit(entry);
    CXFile file;
    clang_getExpansionLocation(clang_getCursorLocation(entry),&file,nullptr,nullptr,nullptr);
    if (exact) return schedule_tokens(tu,file)==0x0bba5d24fb989535ULL;
    std::set<unsigned> flushes;
    for (auto body:children(entry)) if (body.kind==CXCursor_CompoundStmt) for (auto stmt:children(body)) {
        if (stmt.kind!=CXCursor_CallExpr || name(stmt)!="flush" || clang_Cursor_getNumArguments(stmt)!=0) continue;
        bool logger=false;
        auto visit=[&](auto& self,Cursor c)->void {
            if (c.kind==CXCursor_DeclRefExpr && name(c)=="logger") logger=true;
            for (auto child:children(c)) self(self,child);
        };
        visit(visit,stmt);
        if (logger) {
            unsigned offset;
            clang_getExpansionLocation(clang_getRangeStart(clang_getCursorExtent(stmt)),nullptr,nullptr,nullptr,&offset);
            flushes.insert(offset);
        }
    }
    return schedule_tokens(tu,file,flushes)==0x4255af50b8edcd9aULL;
}

// Only called for a matched pair of audited ownership-mutated headers. The declaration
// determines the edit identity. Concrete ranges come from the currently parsed files.
inline void record_spdlog_field(CacheModel& model,CXTranslationUnit tu,CXFile header,CXFile impl,bool pool) {
    auto source=[&](CXFile file) {
        size_t size=0;
        auto data=clang_getFileContents(tu,file,&size);
        if (!data) throw std::runtime_error("missing spdlog source for field repair");
        return std::string(data,size);
    };
    const std::string field=pool?"thread_pool_":"worker_ptr";
    const std::string type=pool?"std::shared_ptr<details::thread_pool>":"std::weak_ptr<async_logger>";
    auto declaration=source(header);
    auto offset=declaration.find(type+" "+field+";");
    if (offset==std::string::npos) throw std::runtime_error("unresolved spdlog field declaration");
    auto location=clang_getLocationForOffset(tu,header,static_cast<unsigned>(offset+type.size()+1));
    auto cursor=clang_getCursor(tu,location);
    if (cursor.kind!=CXCursor_FieldDecl || name(cursor)!=field || pointer_kind(cursor)!=(pool?"shared_ptr":"weak_ptr"))
        throw std::runtime_error("unexpected spdlog ownership declaration");
    auto id=field_id(cursor);
    model.rewrites.emplace(id,CacheModel::TypeEdit{offset,type,
        pool?"std::weak_ptr<details::thread_pool>":"async_logger_ptr",str(clang_getFileName(header))});
    CacheModel::ProtocolField candidate{cursor,pool?"weaken_and_lock":"strengthen",{}};
    auto body=source(impl);
    const std::string prefix=pool?"auto pool_ptr = ":"";
    const std::string old=pool?field:"if(auto worker=incoming_async_msg.worker_ptr.lock()) worker->";
    const std::string replacement=pool?field+".lock()":"incoming_async_msg.worker_ptr->";
    for (size_t pos=0;(pos=body.find(prefix+old,pos))!=std::string::npos;pos+=old.size()) {
        pos+=prefix.size();
        candidate.uses.push_back({pos,old,replacement,str(clang_getFileName(impl))});
    }
    if (candidate.uses.size()!=2) throw std::runtime_error("unreviewed spdlog field use sites");
    model.protocol_fields.emplace(id,std::move(candidate));
}

inline CacheEffects validate_spdlog_schedule(Cursor entry,unsigned through,CacheModel* model=nullptr) {
    if (through && (name(entry)!="main" || !synchronized_reset(entry,through)))
        throw std::runtime_error("fenced spdlog schedule requires the pool-release or sender-release checkpoint");
    if (through && !reviewed_spdlog_entry(entry,true))
        throw std::runtime_error("unreviewed queue schedule or callback in probe");
    auto tu=clang_Cursor_getTranslationUnit(entry);
    std::map<std::string,CXFile> includes;
    clang_getInclusions(tu,[](CXFile file,CXSourceLocation*,unsigned,CXClientData context) {
        auto path=fs::u8path(str(clang_getFileName(file))).generic_u8string();
        auto pos=path.rfind("/spdlog/");
        if (pos!=std::string::npos)
            (*static_cast<std::map<std::string,CXFile>*>(context))[path.substr(pos+8)]=file;
    },&includes);
    struct Reviewed { const char* file; uint64_t original, alternate; };
    const Reviewed reviewed[]={
        {"async_logger-inl.h",0x9db5a9a7dd0d193cULL,0x68757ec373de9082ULL},
        {"async_logger.h",0xe3355e6222307571ULL,0x77f20c470cbf610eULL},
        {"details/thread_pool-inl.h",0xd58834d49e8bb343ULL,0x1d51c202db83a8a7ULL},
        {"details/thread_pool.h",0xeca6284a9d14027fULL,0xf206da4d2aab5a42ULL},
        {"logger.h",0x21afb5227c576cb9ULL,0},{"logger-inl.h",0x2e7d0dfcb5b7644eULL,0},
        {"details/circular_q.h",0x4c3c956dccb841fULL,0},
        {"details/mpmc_blocking_q.h",0x90f100baae5d3fcaULL,0},{"sinks/ostream_sink.h",0x1b3826d1c439777ULL,0}};
    CacheEffects caches;
    std::set<std::string> alternate;
    Cursor member=clang_getNullCursor();
    for (auto& r:reviewed) {
        auto it=includes.find(r.file);
        auto hash=it==includes.end()?0:header_fingerprint(tu,it->second);
        if (hash && hash!=r.original && hash!=r.alternate)
            hash=reviewed_cache_header(tu,it->second,r.file,caches,member,model);
        if (hash && hash==r.alternate) alternate.insert(r.file);
        if (!hash || (hash!=r.original && hash!=r.alternate))
            throw std::runtime_error(std::string("unreviewed spdlog ownership effect in ")+r.file);
    }
    for (const auto& [site,cache]:caches)
        if (cache.storage==CacheStorage::Member && !clang_equalCursors(cache.declaration,member))
            throw std::runtime_error("unreviewed pool cache member");
    if (model) {
        for (bool pool:{true,false}) {
            auto header=pool?"async_logger.h":"details/thread_pool.h";
            auto impl=pool?"async_logger-inl.h":"details/thread_pool-inl.h";
            if (alternate.count(header)!=alternate.count(impl))
                throw std::runtime_error("inconsistent spdlog field declaration and use sites");
            if (alternate.count(header)) record_spdlog_field(*model,tu,includes.at(header),includes.at(impl),pool);
        }
    }
    return caches;
}
