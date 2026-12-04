#pragma once

// Keep the implementation TU alive for all paths that cite its declarations.
struct BlackboardImplementation : CacheModel {
    BlackboardImplementation():CacheModel("blackboard_cache_release") {}
    CXTranslationUnit tu=nullptr;
    std::string file;
    unsigned allocation=0;
    Cursor value_field=clang_getNullCursor();
    ~BlackboardImplementation() { if (tu) clang_disposeTranslationUnit(tu); }
};

inline Cursor board_api_header(Cursor node) {
    for (const char* op:{"parent","rootBlackboard","getEntry","getAnyLocked"})
        if (bt_method(node,"Blackboard",op)) return clang_getCursorReferenced(node);
    for (auto child:children(node)) {
        auto result=board_api_header(child);
        if (!clang_Cursor_isNull(result)) return result;
    }
    return clang_getNullCursor();
}

// Straight-line Entry lifetime probes observe a weak handle after normal local
// operations. Resolve the implementation independently of unrelated functions in the TU.
inline bool board_entry_observer(Cursor body,Cursor api) {
    if (name(api)!="getEntry") return false;
    CXFile file=nullptr;
    clang_getExpansionLocation(clang_getCursorLocation(api),&file,nullptr,nullptr,nullptr);
    if (!file || fs::u8path(str(clang_getFileName(file))).filename()!="blackboard.h") return false;
    auto stmts=children(body);
    if (stmts.empty() || stmts.back().kind!=CXCursor_ReturnStmt) return false;
    for (size_t i=0;i+1<stmts.size();++i)
        if (stmts[i].kind!=CXCursor_DeclStmt && stmts[i].kind!=CXCursor_IfStmt && expression_call(stmts[i]).kind!=CXCursor_CallExpr) return false;
    auto returned=children(stmts.back());
    if (returned.size()!=1) return false;
    auto call=expression_call(returned.front());
    return call.kind==CXCursor_CallExpr && name(clang_getCursorReferenced(call))=="expired" &&
           in_std(clang_getCursorReferenced(call));
}

inline void read_board_effects(BlackboardImplementation& impl,CXFile file) {
    size_t size=0;
    auto bytes=clang_getFileContents(impl.tu,file,&size);
    if (!bytes) throw std::runtime_error("missing Blackboard implementation source");
    std::string source(bytes,size);
    auto location=[&](size_t offset){return clang_getLocationForOffset(impl.tu,file,static_cast<unsigned>(offset));};
    const std::string alloc="auto entry = std::make_shared<Entry>(info);";
    const std::string locked="return AnyPtrLocked(&entry->value, &entry->entry_mutex)";
    auto a=source.find(alloc), v=source.find(locked);
    if (a==std::string::npos || v==std::string::npos) throw std::runtime_error("unreviewed Blackboard construction or locked reference");
    impl.allocation=static_cast<unsigned>(a+alloc.find("std::make_shared"));
    impl.value_field=clang_getCursorReferenced(clang_getCursor(impl.tu,location(v+locked.find("value"))));
    if (impl.value_field.kind!=CXCursor_FieldDecl || name(impl.value_field)!="value")
        throw std::runtime_error("unresolved Blackboard Entry::value subobject");
    // Each accepted line is a default-constructed local slot and one copy at
    // an audited program point. Its name is obtained from the declaration.
    struct Hook {CacheSite site; const char* anchor; bool before; const char* rhs;};
    const Hook hooks[]={
        {CacheSite::BoardParent,"    return parent;",true,"parent"},
        {CacheSite::BoardRoot,"Blackboard::Ptr prev = parent_bb_.lock();",false,"prev"},
        {CacheSite::BoardLookup,"    return it->second;",true,"it->second"},
        {CacheSite::BoardLocked,"AnyPtrLocked Blackboard::getAnyLocked(const std::string& key)\n{\n  if(auto entry = getEntry(key))\n  {",false,"entry"},
        {CacheSite::BoardCreate,"storage_.insert({ key, entry });",false,"entry"}
    };
    std::vector<std::pair<size_t,size_t>> edits;
    static const std::regex assignment(R"(^\s*static\s+(?:thread_local\s+)?([\w:<>]+)\s+(\w+)\s*;\s*(\w+)\s*=\s*([\w>\-]+)\s*;\s*$)");
    for (const auto& hook:hooks) {
        std::string anchor=hook.anchor;
        if (source.find("\r\n")!=std::string::npos)
            anchor=std::regex_replace(anchor,std::regex("\n"),"\r\n");
        auto pos=source.find(anchor);
        if (pos==std::string::npos || source.find(anchor,pos+1)!=std::string::npos) continue;
        auto start=hook.before?source.rfind('\n',pos-2)+1:source.find('\n',pos+anchor.size())+1;
        auto end=source.find('\n',start);
        if (end==std::string::npos) continue;
        std::string line=source.substr(start,end-start);
        std::smatch m;
        if (!std::regex_match(line,m,assignment) || m[2]!=m[3] || m[4].str()!=hook.rhs) continue;
        auto decl=clang_getCursor(impl.tu,location(start+m.position(2)));
        auto kind=pointer_kind(decl);
        if (decl.kind!=CXCursor_VarDecl || clang_Cursor_getStorageClass(decl)!=CX_SC_Static ||
            (kind!="shared_ptr" && kind!="weak_ptr")) throw std::runtime_error("unsupported Blackboard cache declaration");
        auto storage=clang_getCursorTLSKind(decl)==CXTLS_None?CacheStorage::Static:CacheStorage::ThreadLocal;
        impl.effects.emplace(hook.site,CacheEffect{decl,location(start+m.position(3)),storage,kind=="shared_ptr"});
        impl.record_type(decl,file,start+m.position(1),m[1].str());
        edits.emplace_back(start,end+1-start);
    }
    read_cache_transfers(impl.tu,file,source,impl.effects,&impl,edits,true);
    std::sort(edits.rbegin(),edits.rend());
    for (auto [at,length]:edits) source.erase(at,length);
    uint64_t hash=14695981039346656037ULL;
    for (size_t i=0;i<source.size();++i) {
        if (source[i]=='\r' && i+1<source.size() && source[i+1]=='\n') continue;
        hash=(hash^static_cast<unsigned char>(source[i]))*1099511628211ULL;
    }
    if (hash!=0x09efa1b677f6c4bbULL) throw std::runtime_error("unreviewed ownership effect in src/blackboard.cpp");
}

std::vector<std::string> flags(const std::string& dir,const std::string& file);

inline void load_board_implementation(BlackboardImplementation& impl,CXIndex index,const std::string& db,Cursor api) {
    CXFile header;
    clang_getExpansionLocation(clang_getCursorLocation(api),&header,nullptr,nullptr,nullptr);
    auto path=fs::absolute(fs::u8path(str(clang_getFileName(header)))).lexically_normal();
    auto root=path.parent_path().parent_path().parent_path();
    auto cpp=(root/"src/blackboard.cpp").lexically_normal();
    impl.file=cpp.u8string();
    CXCompilationDatabase_Error err;
    auto database=clang_CompilationDatabase_fromDirectory(db.c_str(),&err);
    if (!database) throw std::runtime_error("missing Blackboard implementation database");
    auto commands=clang_CompilationDatabase_getAllCompileCommands(database);
    unsigned found=0;
    for (unsigned i=0;i<clang_CompileCommands_getSize(commands);++i) {
        auto command=clang_CompileCommands_getCommand(commands,i);
        auto f=fs::u8path(str(clang_CompileCommand_getFilename(command)));
        if (f.filename()!=cpp.filename()) continue;
        if (!f.is_absolute()) f=fs::u8path(str(clang_CompileCommand_getDirectory(command)))/f;
        std::error_code ec;
        if (fs::equivalent(f,cpp,ec)) ++found;
    }
    clang_CompileCommands_dispose(commands);
    clang_CompilationDatabase_dispose(database);
    if (found!=1) throw std::runtime_error("expected one explicit compile command for src/blackboard.cpp");
    auto args=flags(db,impl.file);
    std::vector<const char*> argv;
    for (auto& arg:args) argv.push_back(arg.c_str());
    impl.tu=clang_parseTranslationUnit(index,impl.file.c_str(),argv.data(),static_cast<int>(argv.size()),nullptr,0,0);
    if (!impl.tu) throw std::runtime_error("cannot parse src/blackboard.cpp");
    for (unsigned i=0;i<clang_getNumDiagnostics(impl.tu);++i) {
        auto d=clang_getDiagnostic(impl.tu,i);
        bool error=clang_getDiagnosticSeverity(d)>=CXDiagnostic_Error;
        auto message=str(clang_formatDiagnostic(d,clang_defaultDiagnosticDisplayOptions()));
        clang_disposeDiagnostic(d);
        if (error) throw std::runtime_error("Blackboard implementation: "+message);
    }
    for (auto unit:{clang_Cursor_getTranslationUnit(api),impl.tu}) {
        auto board=clang_getFile(unit,path.u8string().c_str());
        auto lock=clang_getFile(unit,(path.parent_path()/"utils/locked_reference.hpp").u8string().c_str());
        if (!board || !lock || header_fingerprint(unit,board)!=0xa203a27de18eafc3ULL ||
            header_fingerprint(unit,lock)!=0x9f16876bb3cf5b7cULL) throw std::runtime_error("unreviewed Blackboard or LockedPtr header");
    }
    read_board_effects(impl,clang_getFile(impl.tu,impl.file.c_str()));
}
