#pragma once
#include <fstream>
#include <functional>
#include <regex>
#include "core/types.hpp"
#include "static_factory.hpp"
#include "constructor.hpp"
#include "spdlog_cache_sites.hpp"
#include "signals2_model.hpp"

// A path owns all mutable protocol data by value. The two const model
// pointers borrow immutable descriptions owned by the enclosing analysis.

struct ProtocolCacheState {
    // Storage instances are keyed by declaration site and lifetime owner. A worker
    // TLS slot belongs to its pool's sole worker; producer TLS belongs to main.
    CacheEffects cache_effects;
    struct CacheKey {
        CacheSite site;
        size_t owner;
        unsigned index;
        bool operator<(const CacheKey& other) const {
            return std::tie(site,owner,index)<std::tie(other.site,other.owner,other.index);
        }
    };
    struct CacheSlot {
        Value value;
        size_t initialized;
        size_t writer;
        CXSourceLocation write{};
        int source=-1;
    };
    std::map<CacheKey,CacheSlot> cache_slots;
    size_t cache_sequence=0;
    std::vector<std::string> cache_events;
    using CacheDeltas=std::vector<std::pair<OwnerGroup,int>>;
    std::vector<std::string> cache_decisions;
};

struct SpdlogProtocolState {
    // Member transfers for the checked fenced schedule. Protocol-only state is
    // local to the path; this schedule has no modeled user procedure calls.
    bool spdlog_protocol=false;
    bool headers_checked=false;
    std::set<OwnerGroup> pools;
    std::map<OwnerGroup,std::string> message_labels;
    std::vector<std::string> protocol_events,protocol_checks;
    std::map<std::string,unsigned> protocol_metrics;
    Cursor logger_pool_field=clang_getNullCursor();
    Cursor message_worker=clang_getNullCursor();
    unsigned protocol_line=0;
    std::set<OwnerGroup> gated_pools;
};

struct Signals2ProtocolState {
    const signals2_model::Model* signals=nullptr;
    using SignalAddress=std::pair<OwnerGroup,std::string>;
    struct Subscription { OwnerGroup object; signals2_model::Slot shape; bool connected; SignalAddress signal;
        std::optional<unsigned> handle;
        unsigned handle_generation=0;
        bool cancel=true;
        std::optional<SignalAddress> destination; };
    std::map<unsigned,OwnerGroup> local_signals;
    std::map<unsigned,std::optional<OwnerGroup>> connections;
    std::vector<Subscription> subscriptions;
    std::map<unsigned,unsigned> handle_generations;
    unsigned signal_site=0;
    size_t signal_depth=0;
    std::vector<std::string> signal_timeline;
    std::vector<std::string> signal_disposals;
    std::vector<std::string> signal_events;
    std::set<size_t> observed_targets;
    std::set<std::string> delivery_obligations;
    std::vector<std::string> signal_points;
    unsigned delivered=0;
};

struct BlackboardProtocolState {
    // Summaries of the audited out-of-line Blackboard operations, on the same
    // control-block graph and cache slots as the rest of the executor.
    const BlackboardImplementation* bt_impl=nullptr;
    std::map<OwnerGroup,std::map<std::string,Value>> board_entries;
    std::map<unsigned,std::optional<StoredAddress>> locked_views;
    std::vector<std::string> board_aliases;
    std::optional<int> board_return;
};
