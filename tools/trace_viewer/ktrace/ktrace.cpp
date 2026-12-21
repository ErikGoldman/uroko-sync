#include "ktrace.hpp"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace ktrace {
namespace {

template <typename T>
T read_pod(const std::vector<std::uint8_t>& bytes, std::size_t& offset) {
    static_assert(std::is_integral<T>::value, "trace pod must be integral");
    if (offset + sizeof(T) > bytes.size()) {
        throw std::runtime_error("ktrace record is truncated");
    }
    std::uint64_t raw = 0;
    for (std::size_t byte = 0; byte < sizeof(T); ++byte) {
        raw |= std::uint64_t{bytes[offset + byte]} << (byte * 8U);
    }
    offset += sizeof(T);
    return static_cast<T>(raw);
}

std::string read_string(const std::vector<std::uint8_t>& bytes, std::size_t& offset) {
    const std::uint32_t size = read_pod<std::uint32_t>(bytes, offset);
    if (offset + size > bytes.size()) {
        throw std::runtime_error("ktrace string is truncated");
    }
    std::string value(reinterpret_cast<const char*>(bytes.data() + offset), size);
    offset += size;
    return value;
}

std::vector<SyncPayloadTraceScope> read_payload_scopes(const std::vector<std::uint8_t>& bytes, std::size_t& offset) {
    const std::uint32_t count = read_pod<std::uint32_t>(bytes, offset);
    std::vector<SyncPayloadTraceScope> scopes;
    scopes.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        SyncPayloadTraceScope scope;
        scope.id = read_pod<std::uint32_t>(bytes, offset);
        scope.parent = read_pod<std::uint32_t>(bytes, offset);
        scope.name = read_string(bytes, offset);
        scope.begin_bits = read_pod<std::uint64_t>(bytes, offset);
        scope.end_bits = read_pod<std::uint64_t>(bytes, offset);
        scope.payload_bits = read_pod<std::uint64_t>(bytes, offset);
        scopes.push_back(std::move(scope));
    }
    return scopes;
}

std::uint8_t read_trace_byte(std::ifstream& file) {
    char byte = 0;
    file.read(&byte, 1);
    if (!file) {
        throw std::runtime_error("ktrace header is truncated");
    }
    return static_cast<std::uint8_t>(byte);
}

std::uint16_t read_trace_u16(std::ifstream& file) {
    const std::uint16_t lo = read_trace_byte(file);
    const std::uint16_t hi = read_trace_byte(file);
    return static_cast<std::uint16_t>(lo | (hi << 8U));
}

std::uint32_t read_trace_u32(std::ifstream& file) {
    std::uint32_t value = 0;
    for (std::size_t byte = 0; byte < 4U; ++byte) {
        value |= std::uint32_t{read_trace_byte(file)} << (byte * 8U);
    }
    return value;
}

std::uint64_t read_trace_u64(std::ifstream& file) {
    std::uint64_t value = 0;
    for (std::size_t byte = 0; byte < 8U; ++byte) {
        value |= std::uint64_t{read_trace_byte(file)} << (byte * 8U);
    }
    return value;
}

bool is_known_trace_event_type(std::uint8_t value) noexcept {
    return value >= static_cast<std::uint8_t>(SyncTraceEventType::ClientConnected) &&
        value <= static_cast<std::uint8_t>(SyncTraceEventType::SerializationPayloadTagName);
}

bool is_known_ktrace_flags(std::uint32_t flags) noexcept {
    constexpr std::uint32_t known_flags = ktrace_flag_packet_logs | ktrace_flag_serialization_payloads;
    return (flags & ~known_flags) == 0U;
}

bool has_valid_record_type_at(std::ifstream& file, std::uint64_t offset, std::uint64_t file_size) {
    if (offset >= file_size) {
        return false;
    }

    file.clear();
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    const int type_byte = file.get();
    return type_byte != std::char_traits<char>::eof() &&
        is_known_trace_event_type(static_cast<std::uint8_t>(type_byte));
}

KTraceFileHeader read_trace_file_header(std::ifstream& file, const std::string& path) {
    char magic[8]{};
    file.read(magic, sizeof(magic));
    if (std::string(magic, sizeof(magic)) != "KTRACE03") {
        static constexpr char hex[] = "0123456789abcdef";
        std::ostringstream message;
        message << "unsupported ktrace magic in " << path << ": got ";
        for (const char byte : magic) {
            const auto value = static_cast<unsigned char>(byte);
            message << hex[value >> 4U] << hex[value & 0x0fU];
        }
        throw std::runtime_error(message.str());
    }

    KTraceFileHeader header;
    header.path = path;
    header.version = read_trace_u16(file);
    if (header.version != ktrace_format_version) {
        std::ostringstream message;
        message << "unsupported ktrace version in " << path
            << ": expected " << ktrace_format_version
            << ", got " << header.version;
        throw std::runtime_error(message.str());
    }
    header.role = static_cast<SyncTraceRole>(read_trace_byte(file));
    header.recorded_unix_ns = read_trace_u64(file);
    const std::uint64_t client_offset = static_cast<std::uint64_t>(file.tellg());
    const std::uint64_t stored_client = read_trace_u64(file);
    header.client = static_cast<ClientId>(stored_client);
    header.flags = read_trace_u32(file);
    header.data_offset = static_cast<std::uint64_t>(file.tellg());
    std::error_code ec;
    header.file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        header.file_size = header.data_offset;
    }
    if (stored_client > std::numeric_limits<ClientId>::max() ||
        !is_known_ktrace_flags(header.flags) ||
        (!has_valid_record_type_at(file, header.data_offset, header.file_size) &&
            client_offset + 5U < header.file_size)) {
        file.clear();
        file.seekg(static_cast<std::streamoff>(client_offset), std::ios::beg);
        const std::uint8_t short_client = read_trace_byte(file);
        const std::uint32_t short_flags = read_trace_u32(file);
        const std::uint64_t short_data_offset = static_cast<std::uint64_t>(file.tellg());
        if (is_known_ktrace_flags(short_flags) &&
            has_valid_record_type_at(file, short_data_offset, header.file_size)) {
            header.client = short_client;
            header.flags = short_flags;
            header.data_offset = short_data_offset;
        }
    }
    file.clear();
    file.seekg(static_cast<std::streamoff>(header.data_offset), std::ios::beg);
    return header;
}

SyncTraceEvent read_event_payload(
    SyncTraceEventType type,
    const std::vector<std::uint8_t>& payload) {
    std::size_t offset = 0;
    SyncTraceEvent event;
    event.type = type;
    event.role = static_cast<SyncTraceRole>(read_pod<std::uint8_t>(payload, offset));
    event.client = static_cast<ClientId>(read_pod<std::uint64_t>(payload, offset));
    event.frame = read_pod<std::uint32_t>(payload, offset);
    event.server_entity = Entity{read_pod<std::uint64_t>(payload, offset)};
    event.local_entity = Entity{read_pod<std::uint64_t>(payload, offset)};
    event.client_network_id = read_pod<std::uint64_t>(payload, offset);
    event.wire_network_id = read_pod<std::uint32_t>(payload, offset);
    event.network_version = read_pod<std::uint32_t>(payload, offset);
    event.archetype = SyncArchetypeId{read_pod<std::uint32_t>(payload, offset)};
    event.component = Entity{read_pod<std::uint64_t>(payload, offset)};
    event.tag = Entity{read_pod<std::uint64_t>(payload, offset)};
    event.cue_type = read_pod<std::uint16_t>(payload, offset);
    event.previous_mode = static_cast<ReplicationClientMode>(read_pod<std::uint8_t>(payload, offset));
    event.mode = static_cast<ReplicationClientMode>(read_pod<std::uint8_t>(payload, offset));
    event.remove = read_pod<std::uint8_t>(payload, offset) != 0U;
    event.data = read_string(payload, offset);
    event.component_name = read_string(payload, offset);
    event.payload_source = static_cast<SyncTracePayloadSource>(read_pod<std::uint8_t>(payload, offset));
    event.wire_bits = read_pod<std::uint64_t>(payload, offset);
    event.payload_bits = read_pod<std::uint64_t>(payload, offset);
    event.payload_tag_bits = read_pod<std::uint8_t>(payload, offset);
    event.payload_scopes = read_payload_scopes(payload, offset);
    if (offset != payload.size()) {
        throw std::runtime_error("ktrace record has trailing bytes");
    }
    return event;
}

int payload_tag_index(std::uint8_t tag_bit) noexcept {
    for (int index = 0; index < 8; ++index) {
        if (tag_bit == (1U << index)) {
            return index;
        }
    }
    return -1;
}

ClientEntityNetworkId event_network_key(const SyncTraceEvent& event) {
    if (event.role == SyncTraceRole::Server && event.server_entity) {
        return event.server_entity.value;
    }
    if (event.client_network_id != invalid_client_entity_network_id) {
        return event.client_network_id;
    }
    if (event.client != invalid_client_id && event.wire_network_id != 0U) {
        return make_client_entity_network_id(event.client, event.wire_network_id, event.network_version);
    }
    if (event.server_entity) {
        return event.server_entity.value;
    }
    return invalid_client_entity_network_id;
}

KTraceFrameRun& root_run(KTraceComponentRow& row) {
    if (row.runs.empty()) {
        KTraceFrameRun run;
        run.start_frame = 0;
        row.runs.push_back(std::move(run));
        row.active_run = 0;
    }
    if (row.active_run == invalid_trace_run || row.active_run >= row.runs.size()) {
        row.active_run = 0;
    }
    return row.runs[0];
}

KTraceFrameRun& active_run(KTraceComponentRow& row) {
    (void)root_run(row);
    return row.runs[row.active_run];
}

void add_cell_state(KTraceFrameRun& run, SyncFrame frame, KTraceCellState state, std::uint32_t event_index) {
    auto found = std::lower_bound(run.frames.begin(), run.frames.end(), frame, [](const KTraceFrameCell& cell, SyncFrame target) {
        return cell.frame < target;
    });
    if (found == run.frames.end() || found->frame != frame) {
        found = run.frames.insert(found, KTraceFrameCell{frame, 0, {}});
    }
    found->state_mask |= static_cast<std::uint32_t>(state);
    if (event_index != std::numeric_limits<std::uint32_t>::max() &&
        std::find(found->event_indices.begin(), found->event_indices.end(), event_index) ==
        found->event_indices.end()) {
        found->event_indices.push_back(event_index);
    }
}

void add_cell_state(KTraceComponentRow& row, SyncFrame frame, KTraceCellState state, std::uint32_t event_index) {
    add_cell_state(active_run(row), frame, state, event_index);
}

KTraceFrameRun* run_containing_event(KTraceComponentRow& row, SyncFrame frame, std::uint32_t event_index) {
    KTraceFrameRun* selected = nullptr;
    for (KTraceFrameRun& run : row.runs) {
        KTraceFrameCell* cell = nullptr;
        auto found = std::find_if(run.frames.begin(), run.frames.end(), [frame](const KTraceFrameCell& candidate) {
            return candidate.frame == frame;
        });
        if (found != run.frames.end()) {
            cell = &*found;
        }
        if (cell != nullptr &&
            std::find(cell->event_indices.begin(), cell->event_indices.end(), event_index) != cell->event_indices.end()) {
            selected = &run;
        }
    }
    return selected;
}

Entity cue_row_component() noexcept {
    return Entity{std::uint64_t{1} << 63U};
}

void add_cell_event(KTraceComponentRow& row, SyncFrame frame, std::uint32_t event_index) {
    add_cell_state(row, frame, static_cast<KTraceCellState>(0), event_index);
}

KTraceComponentRow& component_row(std::vector<KTraceComponentRow>& rows, Entity component) {
    auto found = std::find_if(rows.begin(), rows.end(), [component](const KTraceComponentRow& row) {
        return row.component == component;
    });
    if (found == rows.end()) {
        KTraceComponentRow row;
        row.component = component;
        row.runs.push_back(KTraceFrameRun{});
        row.active_run = 0;
        rows.push_back(std::move(row));
        return rows.back();
    }
    (void)root_run(*found);
    return *found;
}

const KTraceFrameCell* find_cell(const KTraceFrameRun& run, SyncFrame frame) {
    const auto found = std::find_if(run.frames.begin(), run.frames.end(), [frame](const KTraceFrameCell& cell) {
        return cell.frame == frame;
    });
    return found != run.frames.end() ? &*found : nullptr;
}

void copy_split_frame_authoritative_state(
    const KTraceComponentRow& row,
    KTraceFrameRun& child,
    SyncFrame frame,
    const KTraceSourceHistory& source) {
    if (row.active_run >= row.runs.size()) {
        return;
    }
    const KTraceFrameRun& parent = row.runs[row.active_run];
    const KTraceFrameCell* parent_cell = find_cell(parent, frame);
    if (parent_cell == nullptr) {
        return;
    }
    for (std::uint32_t event_index : parent_cell->event_indices) {
        if (event_index >= source.records.size()) {
            continue;
        }
        const SyncTraceEventType type = source.records[event_index].event.type;
        if (type == SyncTraceEventType::ComponentReceived) {
            add_cell_state(child, frame, KTraceCellState::ReceivedFromServer, event_index);
        }
    }
}

KTraceFrameRun& ensure_resimulation_run(KTraceComponentRow& row, SyncFrame frame, const KTraceSourceHistory& source) {
    (void)root_run(row);
    if (!row.pending_run_split) {
        return active_run(row);
    }
    const KTraceRunId parent = row.active_run;
    KTraceFrameRun child;
    child.start_frame = row.pending_split_frame;
    child.prev = parent;
    row.runs.push_back(std::move(child));
    const KTraceRunId child_id = static_cast<KTraceRunId>(row.runs.size() - 1U);
    row.runs[parent].next.push_back(child_id);
    copy_split_frame_authoritative_state(row, row.runs[child_id], row.pending_split_frame, source);
    if (frame != row.pending_split_frame) {
        copy_split_frame_authoritative_state(row, row.runs[child_id], frame, source);
    }
    add_cell_state(row.runs[child_id], row.pending_split_frame, KTraceCellState::Resimulated, std::numeric_limits<std::uint32_t>::max());
    row.active_run = child_id;
    row.pending_run_split = false;
    row.pending_split_frame = 0;
    return row.runs[child_id];
}

KTraceEntityRow& entity_row(std::vector<KTraceEntityRow>& rows, const SyncTraceEvent& event) {
    const ClientEntityNetworkId key = event_network_key(event);
    auto found = std::find_if(rows.begin(), rows.end(), [key](const KTraceEntityRow& row) {
        return row.client_network_id == key;
    });
    if (found == rows.end()) {
        KTraceEntityRow row;
        row.client_network_id = key;
        row.wire_network_id = event.wire_network_id;
        row.network_version = event.network_version;
        row.server_entity = event.server_entity;
        row.local_entity = event.local_entity;
        row.archetype = event.archetype;
        rows.push_back(row);
        return rows.back();
    }
    if (event.server_entity) {
        found->server_entity = event.server_entity;
    }
    if (event.local_entity) {
        found->local_entity = event.local_entity;
    }
    if (event.archetype != invalid_sync_archetype_id) {
        found->archetype = event.archetype;
    }
    if (event.wire_network_id != 0U) {
        found->wire_network_id = event.wire_network_id;
    }
    if (event.network_version != 0U) {
        found->network_version = event.network_version;
    }
    return *found;
}

}  // namespace

KTraceStreamReader::KTraceStreamReader(const std::string& path)
    : file_(path, std::ios::binary) {
    if (!file_) {
        throw std::runtime_error("failed to open ktrace file");
    }
    header_ = read_trace_file_header(file_, path);
    position_ = header_.data_offset;
}

bool KTraceStreamReader::read_next(KTraceRecord& out) {
    const int type_byte = file_.get();
    if (type_byte == std::char_traits<char>::eof()) {
        position_ = header_.file_size;
        return false;
    }
    if (!file_) {
        position_ = header_.file_size;
        return false;
    }
    const auto type = static_cast<SyncTraceEventType>(static_cast<std::uint8_t>(type_byte));

    std::uint8_t record_header[12]{};
    file_.read(reinterpret_cast<char*>(record_header), sizeof(record_header));
    if (file_.gcount() != static_cast<std::streamsize>(sizeof(record_header))) {
        position_ = header_.file_size;
        return false;
    }
    std::uint64_t timestamp_us = 0;
    for (std::size_t byte = 0; byte < 8U; ++byte) {
        timestamp_us |= std::uint64_t{record_header[byte]} << (byte * 8U);
    }
    std::uint32_t payload_size = 0;
    for (std::size_t byte = 0; byte < 4U; ++byte) {
        payload_size |= std::uint32_t{record_header[8U + byte]} << (byte * 8U);
    }

    std::vector<std::uint8_t> payload(payload_size);
    if (payload_size != 0U) {
        file_.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
        if (file_.gcount() != static_cast<std::streamsize>(payload.size())) {
            position_ = header_.file_size;
            return false;
        }
    }
    position_ = static_cast<std::uint64_t>(file_.tellg());
    out = KTraceRecord{read_event_payload(type, payload), timestamp_us};
    return true;
}

KTraceSourceHistory build_source_history(KTraceFile file) {
    KTraceSourceHistory source;
    source.role = file.role;
    source.client = file.client;
    source.path = std::move(file.path);
    source.recorded_unix_ns = file.recorded_unix_ns;
    source.flags = file.flags;
    source.records = std::move(file.records);
    source.component_names = std::move(file.component_names);
    source.cue_names = std::move(file.cue_names);
    source.payload_tag_names = std::move(file.payload_tag_names);

    std::unordered_map<ClientEntityNetworkId, ReplicationClientMode> modes;
    std::unordered_map<ClientEntityNetworkId, std::unordered_map<std::uint64_t, bool>> predicted_conflicts;

    for (std::size_t index = 0; index < source.records.size(); ++index) {
        const SyncTraceEvent& event = source.records[index].event;
        const auto event_index = static_cast<std::uint32_t>(index);
        if (event.client_network_id == invalid_client_entity_network_id &&
            !event.server_entity && !event.local_entity && event.wire_network_id == 0U) {
            if (event.type == SyncTraceEventType::ComponentName && event.component && !event.data.empty()) {
                source.component_names[event.component.value] = event.data;
            }
            if (event.type == SyncTraceEventType::CueName && !event.data.empty()) {
                source.cue_names[event.cue_type] = event.data;
            }
            if (event.type == SyncTraceEventType::SerializationPayloadTagName && !event.data.empty()) {
                const int tag_index = payload_tag_index(event.payload_tag_bits);
                if (tag_index >= 0) {
                    source.payload_tag_names[static_cast<std::size_t>(tag_index)] = event.data;
                }
            }
            continue;
        }
        if (event.type == SyncTraceEventType::ComponentName) {
            if (event.component && !event.data.empty()) {
                source.component_names[event.component.value] = event.data;
            }
            continue;
        }
        if (event.type == SyncTraceEventType::CueName) {
            if (!event.data.empty()) {
                source.cue_names[event.cue_type] = event.data;
            }
            continue;
        }
        KTraceEntityRow& entity = entity_row(source.entities, event);
        const ClientEntityNetworkId key = entity.client_network_id;
        if (event.type == SyncTraceEventType::ModeChanged) {
            modes[key] = event.mode;
            continue;
        }
        if (event.type == SyncTraceEventType::EntityStartedSyncing ||
            event.type == SyncTraceEventType::EntityReceived) {
            continue;
        }
        if (event.type == SyncTraceEventType::EntityDestroyed) {
            KTraceComponentRow& row = component_row(entity.components, Entity{});
            add_cell_state(row, event.frame, KTraceCellState::EntityDestroyed, event_index);
            continue;
        }
        switch (event.type) {
        case SyncTraceEventType::ComponentSent:
            if (!event.component) {
                break;
            }
            {
            KTraceComponentRow& row = component_row(entity.components, event.component);
            add_cell_state(row, event.frame, KTraceCellState::SentToClient, event_index);
            }
            break;
        case SyncTraceEventType::ComponentReceived:
            if (!event.component) {
                break;
            }
            {
            KTraceComponentRow& row = component_row(entity.components, event.component);
            add_cell_state(row, event.frame, KTraceCellState::ReceivedFromServer, event_index);
            }
            break;
        case SyncTraceEventType::ComponentApplied:
            if (!event.component) {
                break;
            }
            {
            KTraceComponentRow& row = component_row(entity.components, event.component);
            add_cell_state(row, event.frame, KTraceCellState::Applied, event_index);
            }
            break;
        case SyncTraceEventType::ComponentRemoved:
            if (!event.component) {
                break;
            }
            {
            KTraceComponentRow& row = component_row(entity.components, event.component);
            add_cell_state(row, event.frame, KTraceCellState::Removed, event_index);
            }
            break;
        case SyncTraceEventType::BufferedStarved:
        case SyncTraceEventType::InputStarved:
            {
            KTraceComponentRow& row = component_row(entity.components, event.component);
            add_cell_state(row, event.frame, KTraceCellState::Starved, event_index);
            }
            break;
        case SyncTraceEventType::PredictionRollbackConflict: {
            if (!event.component) {
                break;
            }
            KTraceComponentRow& row = component_row(entity.components, event.component);
            add_cell_state(row, event.frame, KTraceCellState::Mispredicted, event_index);
            row.pending_run_split = true;
            row.pending_split_frame = event.frame;
            predicted_conflicts[key][(std::uint64_t{event.component.value} << 32U) | event.frame] = true;
            break;
        }
        case SyncTraceEventType::RollbackReason: {
            if (!event.component) {
                break;
            }
            KTraceComponentRow& row = component_row(entity.components, event.component);
            add_cell_event(row, event.frame, event_index);
            break;
        }
        case SyncTraceEventType::ClockSkew: {
            KTraceComponentRow& row = component_row(entity.components, event.component);
            add_cell_event(row, event.frame, event_index);
            break;
        }
        case SyncTraceEventType::CueEmitted: {
            KTraceComponentRow& row = component_row(entity.components, cue_row_component());
            add_cell_state(row, event.frame, KTraceCellState::CueEmitted, event_index);
            break;
        }
        case SyncTraceEventType::CueSent: {
            KTraceComponentRow& row = component_row(entity.components, cue_row_component());
            add_cell_state(row, event.frame, KTraceCellState::CueSent, event_index);
            break;
        }
        case SyncTraceEventType::CueReceived: {
            KTraceComponentRow& row = component_row(entity.components, cue_row_component());
            add_cell_state(row, event.frame, KTraceCellState::CueReceived, event_index);
            break;
        }
        case SyncTraceEventType::CuePlayed: {
            KTraceComponentRow& row = component_row(entity.components, cue_row_component());
            add_cell_state(row, event.frame, KTraceCellState::CuePlayed, event_index);
            break;
        }
        case SyncTraceEventType::CueConfirmed: {
            KTraceComponentRow& row = component_row(entity.components, cue_row_component());
            add_cell_state(row, event.frame, KTraceCellState::CueConfirmed, event_index);
            break;
        }
        case SyncTraceEventType::CueRolledBack: {
            KTraceComponentRow& row = component_row(entity.components, cue_row_component());
            add_cell_state(row, event.frame, KTraceCellState::CueRolledBack, event_index);
            break;
        }
        case SyncTraceEventType::ResimulatedFrameComponent: {
            if (!event.component) {
                break;
            }
            KTraceComponentRow& row = component_row(entity.components, event.component);
            KTraceFrameRun& run = ensure_resimulation_run(row, event.frame, source);
            add_cell_state(run, event.frame, KTraceCellState::Resimulated, event_index);
            break;
        }
        case SyncTraceEventType::FrameComponent: {
            if (!event.component) {
                break;
            }
            KTraceComponentRow& row = component_row(entity.components, event.component);
            const ReplicationClientMode mode = modes.count(key) != 0U ? modes[key] : event.mode;
            if (source.role == SyncTraceRole::Server && event.client != invalid_client_id) {
                add_cell_state(row, event.frame, KTraceCellState::InputReceived, event_index);
            } else if (source.role == SyncTraceRole::Client && mode == ReplicationClientMode::BufferedInterpolation) {
                add_cell_state(row, event.frame, KTraceCellState::LocalInterpolated, event_index);
            } else if (source.role == SyncTraceRole::Client && mode == ReplicationClientMode::Predict) {
                add_cell_state(row, event.frame, KTraceCellState::LocalPredicted, event_index);
            }
            break;
        }
        default:
            break;
        }
    }

    for (std::size_t index = 0; index < source.records.size(); ++index) {
        const SyncTraceEvent& event = source.records[index].event;
        if (event.type != SyncTraceEventType::ComponentReceived || !event.component) {
            continue;
        }
        const ClientEntityNetworkId key = event_network_key(event);
        const std::uint64_t conflict_key = (std::uint64_t{event.component.value} << 32U) | event.frame;
        if (predicted_conflicts[key].count(conflict_key) != 0U) {
            continue;
        }
        auto found_entity = std::find_if(source.entities.begin(), source.entities.end(), [key](const KTraceEntityRow& row) {
            return row.client_network_id == key;
        });
        if (found_entity == source.entities.end()) {
            continue;
        }
        KTraceComponentRow& row = component_row(found_entity->components, event.component);
        KTraceFrameRun* run = run_containing_event(row, event.frame, static_cast<std::uint32_t>(index));
        if (run != nullptr) {
            add_cell_state(*run, event.frame, KTraceCellState::PredictedCorrect, static_cast<std::uint32_t>(index));
        }
    }

    return source;
}

}  // namespace ktrace
