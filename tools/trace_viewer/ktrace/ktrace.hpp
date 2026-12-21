#pragma once

// Reads the .ktrace files that the sync library's tracer writes, and builds the per-entity frame history the viewer
// draws. The format is little-endian: an 8-byte magic "KTRACE03", a header, then records of
// (type u8, timestamp_us u64, payload_size u32, payload).

#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace ktrace {

using ClientId = std::uint8_t;
using SyncFrame = std::uint32_t;
using SyncCueTypeId = std::uint16_t;
using ClientEntityNetworkId = std::uint64_t;

inline constexpr ClientId invalid_client_id = std::numeric_limits<ClientId>::max();
inline constexpr ClientEntityNetworkId invalid_client_entity_network_id = 0;

inline constexpr ClientEntityNetworkId make_client_entity_network_id(
    ClientId client,
    std::uint32_t wire_network_id,
    std::uint32_t version) noexcept {
    return ((static_cast<std::uint64_t>(client) & 0xffULL) << 52U) |
        ((static_cast<std::uint64_t>(wire_network_id) & 0xfffffULL) << 32U) |
        static_cast<std::uint64_t>(version);
}

// An ECS entity (or component id) as the writing process saw it. Only meaningful within one trace file: entity ids are
// not stable across the server and clients. Zero means "none".
struct Entity {
    std::uint64_t value = 0;

    constexpr explicit operator bool() const noexcept {
        return value != 0;
    }
};

constexpr bool operator==(Entity lhs, Entity rhs) noexcept {
    return lhs.value == rhs.value;
}

constexpr bool operator!=(Entity lhs, Entity rhs) noexcept {
    return !(lhs == rhs);
}

struct SyncArchetypeId {
    std::uint32_t value = std::numeric_limits<std::uint32_t>::max();
};

inline constexpr SyncArchetypeId invalid_sync_archetype_id{};

constexpr bool operator==(SyncArchetypeId lhs, SyncArchetypeId rhs) noexcept {
    return lhs.value == rhs.value;
}

constexpr bool operator!=(SyncArchetypeId lhs, SyncArchetypeId rhs) noexcept {
    return !(lhs == rhs);
}

enum class ReplicationClientMode {
    Snap,
    BufferedInterpolation,
    Predict
};

enum class SyncTraceRole : std::uint8_t {
    Server = 1,
    Client = 2
};

enum class SyncTraceEventType : std::uint8_t {
    ClientConnected = 1,
    ClientDisconnected = 2,
    EntityStartedSyncing = 3,
    EntityReceived = 4,
    ComponentSent = 5,
    ComponentReceived = 6,
    ComponentApplied = 7,
    ComponentRemoved = 8,
    TagSent = 9,
    TagApplied = 10,
    ModeChanged = 11,
    BufferedStarved = 12,
    PredictionRollbackConflict = 13,
    FrameComponent = 14,
    CueEmitted = 15,
    CueSent = 16,
    CueReceived = 17,
    CuePlayed = 18,
    CueRolledBack = 19,
    CueConfirmed = 20,
    TagReceived = 21,
    EntityDestroyed = 22,
    ResimulatedFrameComponent = 23,
    ComponentName = 24,
    CueName = 25,
    RollbackReason = 26,
    InputStarved = 27,
    PacketLog = 28,
    ClockSkew = 29,
    SerializationPayload = 30,
    SerializationPayloadTagName = 31
};

enum class SyncTracePayloadSource : std::uint8_t {
    Network = 1,
    Replay = 2
};

inline constexpr std::uint8_t sync_trace_payload_tag_outgoing = 1U << 0U;
inline constexpr std::uint8_t sync_trace_payload_tag_incoming = 1U << 1U;

// One named span of a serialized payload, in bits from the payload's start.
struct SyncPayloadTraceScope {
    std::uint32_t id = 0;
    std::uint32_t parent = UINT32_MAX;
    std::string name;
    std::uint64_t begin_bits = 0;
    std::uint64_t end_bits = 0;
    std::uint64_t payload_bits = 0;
};

struct SyncTraceEvent {
    SyncTraceEventType type = SyncTraceEventType::ClientConnected;
    SyncTraceRole role = SyncTraceRole::Server;
    ClientId client = invalid_client_id;
    SyncFrame frame = 0;
    Entity server_entity{};
    Entity local_entity{};
    ClientEntityNetworkId client_network_id = invalid_client_entity_network_id;
    std::uint32_t wire_network_id = 0;
    std::uint32_t network_version = 0;
    SyncArchetypeId archetype = invalid_sync_archetype_id;
    Entity component{};
    Entity tag{};
    SyncCueTypeId cue_type = 0;
    ReplicationClientMode previous_mode = ReplicationClientMode::Snap;
    ReplicationClientMode mode = ReplicationClientMode::Snap;
    bool remove = false;
    SyncTracePayloadSource payload_source = SyncTracePayloadSource::Network;
    std::uint64_t wire_bits = 0;
    std::uint64_t payload_bits = 0;
    std::uint8_t payload_tag_bits = 0;
    std::vector<SyncPayloadTraceScope> payload_scopes;
    std::string data;
    std::string component_name;
};

inline constexpr std::uint16_t ktrace_format_version = 8;
inline constexpr std::uint32_t ktrace_flag_packet_logs = 1U << 0U;
inline constexpr std::uint32_t ktrace_flag_serialization_payloads = 1U << 1U;

struct KTraceRecord {
    SyncTraceEvent event;
    std::uint64_t timestamp_us = 0;
};

struct KTraceFileHeader {
    std::string path;
    SyncTraceRole role = SyncTraceRole::Server;
    ClientId client = invalid_client_id;
    std::uint64_t recorded_unix_ns = 0;
    std::uint16_t version = 0;
    std::uint32_t flags = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t file_size = 0;
};

struct KTraceFile {
    std::string path;
    SyncTraceRole role = SyncTraceRole::Server;
    ClientId client = invalid_client_id;
    std::uint64_t recorded_unix_ns = 0;
    std::uint16_t version = 0;
    std::uint32_t flags = 0;
    std::vector<KTraceRecord> records;
    std::unordered_map<std::uint64_t, std::string> component_names;
    std::unordered_map<std::uint64_t, std::string> cue_names;
    std::array<std::string, 8> payload_tag_names;
};

// Reads one file's header on construction, then its records one at a time. Throws std::runtime_error on an
// unreadable or unsupported header or a malformed record; a truncated final record ends the stream.
class KTraceStreamReader {
public:
    explicit KTraceStreamReader(const std::string& path);

    const KTraceFileHeader& header() const noexcept { return header_; }
    std::uint64_t position() const noexcept { return position_; }
    bool read_next(KTraceRecord& out);

private:
    std::ifstream file_;
    KTraceFileHeader header_;
    std::uint64_t position_ = 0;
};

enum class KTraceCellState : std::uint32_t {
    SentToClient = 1U << 0U,
    ReceivedFromServer = 1U << 1U,
    Applied = 1U << 2U,
    LocalInterpolated = 1U << 3U,
    LocalPredicted = 1U << 4U,
    PredictedCorrect = 1U << 5U,
    Mispredicted = 1U << 6U,
    Starved = 1U << 7U,
    Removed = 1U << 8U,
    EntityDestroyed = 1U << 9U,
    Resimulated = 1U << 10U,
    InputReceived = 1U << 11U,
    CueEmitted = 1U << 12U,
    CueSent = 1U << 13U,
    CueReceived = 1U << 14U,
    CuePlayed = 1U << 15U,
    CueConfirmed = 1U << 16U,
    CueRolledBack = 1U << 17U
};

struct KTraceFrameCell {
    SyncFrame frame = 0;
    std::uint32_t state_mask = 0;
    std::vector<std::uint32_t> event_indices;
};

using KTraceRunId = std::uint32_t;
constexpr KTraceRunId invalid_trace_run = UINT32_MAX;

struct KTraceFrameRun {
    SyncFrame start_frame = 0;
    std::vector<KTraceFrameCell> frames;
    KTraceRunId prev = invalid_trace_run;
    std::vector<KTraceRunId> next;
};

struct KTraceComponentRow {
    Entity component{};
    std::vector<KTraceFrameRun> runs;
    std::vector<KTraceRunId> run_skiplist;
    KTraceRunId active_run = invalid_trace_run;
    bool pending_run_split = false;
    SyncFrame pending_split_frame = 0;
};

struct KTraceEntityRow {
    ClientEntityNetworkId client_network_id = invalid_client_entity_network_id;
    std::uint32_t wire_network_id = 0;
    std::uint32_t network_version = 0;
    Entity server_entity{};
    Entity local_entity{};
    SyncArchetypeId archetype = invalid_sync_archetype_id;
    std::vector<KTraceComponentRow> components;
};

struct KTraceSourceHistory {
    SyncTraceRole role = SyncTraceRole::Server;
    ClientId client = invalid_client_id;
    std::string path;
    std::uint64_t recorded_unix_ns = 0;
    std::uint32_t flags = 0;
    std::vector<KTraceRecord> records;
    std::vector<KTraceEntityRow> entities;
    std::unordered_map<std::uint64_t, std::string> component_names;
    std::unordered_map<std::uint64_t, std::string> cue_names;
    std::array<std::string, 8> payload_tag_names;
};

struct SyncTraceHistory {
    std::vector<KTraceSourceHistory> sources;
};

// Groups a file's records into entity rows, component rows and frame cells; a misprediction starts a new run of the
// row so resimulated frames are drawn beside the ones they replace.
KTraceSourceHistory build_source_history(KTraceFile file);

}  // namespace ktrace
