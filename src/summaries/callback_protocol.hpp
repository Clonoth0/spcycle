#pragma once
#include "core/cursor.hpp"
#include <optional>

namespace callback_protocol {
enum class Receiver { BlackboardSignal, BoostSignal, CallbackSink };
enum class Action { Subscribe, Connect, Notify, Emit, DisconnectAll, Disconnect, Log, Flush };
std::optional<Receiver> receiver(CXType type);
std::optional<Action> action(Cursor call);
Cursor named_boost_target(Cursor call);
struct Message {
    std::optional<long long> explicit_level;
    Cursor constructor=clang_getNullCursor();
    // A missing definition leaves the build's SPDLOG_NO_THREAD_ID setting unknown.
    std::optional<bool> uses_thread_id() const;
};
std::optional<Message> message(Cursor expr);
bool message_field(Cursor expr);
bool message_type(CXType type);
bool function_sequence(CXType type);
bool connection_copy(Cursor expr);
Children container_fields(Cursor var);
}
