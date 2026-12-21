// How the difftest drivers print a traced event, the same way as the Rattle drivers' `print_trace`.
#pragma once

#include "ashiato/sync/tracing.hpp"

#include <string>

namespace difftest {

inline const char* name_of(ashiato::sync::SyncTraceEventType type) {
    using ashiato::sync::SyncTraceEventType;
    switch (type) {
    case SyncTraceEventType::ClientConnected: return "ClientConnected";
    case SyncTraceEventType::ClientDisconnected: return "ClientDisconnected";
    case SyncTraceEventType::EntityStartedSyncing: return "EntityStartedSyncing";
    case SyncTraceEventType::EntityReceived: return "EntityReceived";
    case SyncTraceEventType::ComponentSent: return "ComponentSent";
    case SyncTraceEventType::ComponentReceived: return "ComponentReceived";
    case SyncTraceEventType::ComponentApplied: return "ComponentApplied";
    case SyncTraceEventType::ComponentRemoved: return "ComponentRemoved";
    case SyncTraceEventType::TagSent: return "TagSent";
    case SyncTraceEventType::TagApplied: return "TagApplied";
    case SyncTraceEventType::ModeChanged: return "ModeChanged";
    case SyncTraceEventType::BufferedStarved: return "BufferedStarved";
    case SyncTraceEventType::PredictionRollbackConflict: return "PredictionRollbackConflict";
    case SyncTraceEventType::FrameComponent: return "FrameComponent";
    case SyncTraceEventType::CueEmitted: return "CueEmitted";
    case SyncTraceEventType::CueSent: return "CueSent";
    case SyncTraceEventType::CueReceived: return "CueReceived";
    case SyncTraceEventType::CuePlayed: return "CuePlayed";
    case SyncTraceEventType::CueRolledBack: return "CueRolledBack";
    case SyncTraceEventType::CueConfirmed: return "CueConfirmed";
    case SyncTraceEventType::TagReceived: return "TagReceived";
    case SyncTraceEventType::EntityDestroyed: return "EntityDestroyed";
    case SyncTraceEventType::ResimulatedFrameComponent: return "ResimulatedFrameComponent";
    case SyncTraceEventType::ComponentName: return "ComponentName";
    case SyncTraceEventType::CueName: return "CueName";
    case SyncTraceEventType::RollbackReason: return "RollbackReason";
    case SyncTraceEventType::InputStarved: return "InputStarved";
    case SyncTraceEventType::PacketLog: return "PacketLog";
    case SyncTraceEventType::ClockSkew: return "ClockSkew";
    case SyncTraceEventType::SerializationPayload: return "SerializationPayload";
    case SyncTraceEventType::SerializationPayloadTagName: return "SerializationPayloadTagName";
    }
    return "?";
}

inline const char* traced_name_of(ashiato::sync::ReplicationClientMode mode) {
    using Mode = ashiato::sync::ReplicationClientMode;
    return mode == Mode::Snap ? "Snap" : mode == Mode::Predict ? "Predict" : "BufferedInterpolation";
}

inline std::string line_of(const ashiato::sync::SyncTraceEvent& event) {
    using namespace ashiato::sync;
    std::string line = std::string("  trace ") + (event.role == SyncTraceRole::Server ? "Server " : "Client ") +
        name_of(event.type) + " client=" + std::to_string(event.client) + " frame=" + std::to_string(event.frame) +
        " wire=" + std::to_string(event.wire_network_id) + " version=" + std::to_string(event.network_version) +
        " archetype=" + std::to_string(static_cast<std::int32_t>(event.archetype.value)) +
        " cue=" + std::to_string(event.cue_type) + " " + traced_name_of(event.previous_mode) + ">" +
        traced_name_of(event.mode) + " remove=" + (event.remove ? "true" : "false") +
        " bits=" + std::to_string(event.wire_bits) + " name=" + event.component_name + " text=" + event.data;
    for (const SyncPayloadTraceScope& scope : event.payload_scopes) {
        line += " " + scope.name + "@" + std::to_string(scope.begin_bits) + "+" +
            std::to_string(scope.end_bits - scope.begin_bits);
    }
    return line;
}

}  // namespace difftest
