// The C++ side of the client's differential test: the same steps as `src/main.rt`, printed the same way.
#include "ashiato/sync/sync.hpp"
#include "../../cpp/trace_lines.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

struct Motion {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t v = 0;
};

struct Push {
    std::int32_t push = 0;
};

struct Label {
    std::uint32_t value = 0;
};

struct Link {
    ashiato::sync::EntityReference to;
};

struct Boom {
    std::uint32_t id = 0;
};

// What happened to an entity.
struct Happening {
    ashiato::Entity entity;
    std::string text;
};

std::vector<Happening> cue_log;

std::uint32_t bits_of(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

unsigned long long bits_of(double value) {
    unsigned long long bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

std::int32_t between(std::int32_t from, std::int32_t to, float alpha) {
    return from + static_cast<std::int32_t>(static_cast<float>(to - from) * alpha);
}

}  // namespace

template <>
struct ashiato::sync::SyncComponentTraits<Motion> {
    using Quantized = Motion;
    using Error = Motion;

    static void quantize(const Motion& value, Quantized& out) { out = value; }
    static Motion dequantize(const Quantized& value) { return value; }

    static void serialize(const Quantized* previous, const Quantized& current, ashiato::BitBuffer& out,
                          ashiato::ComponentSerializationContext&) {
        const std::int32_t now[3] = {current.x, current.y, current.v};
        const std::int32_t then[3] = {previous ? previous->x : 0, previous ? previous->y : 0, previous ? previous->v : 0};
        for (int i = 0; i < 3; ++i) {
            const std::uint32_t change = static_cast<std::uint32_t>(now[i]) - static_cast<std::uint32_t>(then[i]);
            out.write_unsigned_bits(previous ? change & 0xffffU : change, previous ? 16U : 32U);
        }
    }

    static bool deserialize(ashiato::BitBuffer& in, const Quantized* previous, Quantized& out,
                            ashiato::ComponentSerializationContext&) {
        const std::int32_t then[3] = {previous ? previous->x : 0, previous ? previous->y : 0, previous ? previous->v : 0};
        std::int32_t now[3];
        for (int i = 0; i < 3; ++i) {
            now[i] = previous ? static_cast<std::int32_t>(static_cast<std::uint32_t>(then[i]) +
                                    static_cast<std::uint32_t>(static_cast<std::int32_t>(
                                        static_cast<std::int16_t>(in.read_unsigned_bits(16U)))))
                              : static_cast<std::int32_t>(in.read_unsigned_bits(32U));
        }
        out = Motion{now[0], now[1], now[2]};
        return true;
    }

    static Quantized interpolate(const Quantized& from, const Quantized& to, float alpha) {
        return Motion{between(from.x, to.x, alpha), between(from.y, to.y, alpha), between(from.v, to.v, alpha)};
    }
    static bool should_roll_back(const Quantized& one, const Quantized& other) {
        const bool differs = one.x != other.x || one.y != other.y || one.v != other.v;
        if (differs) {
            trace_rollback_reason("x " + std::to_string(one.x) + " is " + std::to_string(other.x));
        }
        return differs;
    }
    static void trace(const Quantized& value, SyncTraceStringBuilder& out) {
        out.append("x=" + std::to_string(value.x) + ",y=" + std::to_string(value.y) + ",v=" + std::to_string(value.v));
    }
    static Error compute_error(const Quantized& current, const Quantized& previous) {
        return Motion{previous.x - current.x, previous.y - current.y, previous.v - current.v};
    }
    static Quantized apply_error(const Quantized& current, const Error& error) {
        return Motion{current.x + error.x, current.y + error.y, current.v + error.v};
    }
    static Error blend_out_error(const Error& error, float seconds) {
        return seconds > 0.1f ? Motion{} : Motion{error.x * 3 / 4, error.y * 3 / 4, error.v * 3 / 4};
    }
};

template <>
struct ashiato::sync::SyncComponentTraits<Push> {
    using Quantized = std::int32_t;

    static void quantize(const Push& value, Quantized& out) { out = value.push; }
    static Push dequantize(const Quantized& value) { return Push{value}; }
    static void serialize(const Quantized* previous, const Quantized& current, ashiato::BitBuffer& out,
                          ashiato::ComponentSerializationContext&) {
        if (previous != nullptr) {
            out.write_bool(*previous != current);
            if (*previous == current) {
                return;
            }
        }
        out.write_unsigned_bits(static_cast<std::uint32_t>(current), 32U);
    }
    static bool deserialize(ashiato::BitBuffer& in, const Quantized* previous, Quantized& out,
                            ashiato::ComponentSerializationContext&) {
        if (previous != nullptr && in.read_unsigned_bits(1U) == 0U) {
            out = *previous;
            return true;
        }
        out = static_cast<std::int32_t>(in.read_unsigned_bits(32U));
        return true;
    }
    static bool should_roll_back(const Quantized& one, const Quantized& other) { return one != other; }
    static void trace(const Quantized& value, SyncTraceStringBuilder& out) {
        out.append("push=" + std::to_string(value));
    }
};

template <>
struct ashiato::sync::SyncComponentTraits<Label> {
    using Quantized = std::uint32_t;

    static void quantize(const Label& value, Quantized& out) { out = value.value; }
    static Label dequantize(const Quantized& value) { return Label{value}; }
    static void serialize(const Quantized*, const Quantized& current, ashiato::BitBuffer& out,
                          ashiato::ComponentSerializationContext&) {
        out.write_unsigned_bits(current, 32U);
    }
    static bool deserialize(ashiato::BitBuffer& in, const Quantized*, Quantized& out,
                            ashiato::ComponentSerializationContext&) {
        out = static_cast<std::uint32_t>(in.read_unsigned_bits(32U));
        return true;
    }
    static bool should_roll_back(const Quantized& one, const Quantized& other) { return one != other; }
};

template <>
struct ashiato::sync::SyncComponentTraits<Link> {
    using Quantized = Link;
    static constexpr bool references_entities = true;

    static void quantize(const Link& value, Quantized& out) { out = value; }
    static Link dequantize(const Quantized& value) { return value; }
    static void serialize(const Quantized*, const Quantized& current, ashiato::BitBuffer& out,
                          ashiato::ComponentSerializationContext& context) {
        (void)write_entity_reference(out, current.to, *static_cast<EntityReferenceContext*>(context.userContext));
    }
    static bool deserialize(ashiato::BitBuffer& in, const Quantized*, Quantized& out,
                            ashiato::ComponentSerializationContext& context) {
        return read_entity_reference(in, *static_cast<EntityReferenceContext*>(context.userContext), out.to);
    }
};

template <>
struct ashiato::sync::SyncCueTraits<Boom> {
    static void serialize(const Boom& cue, ashiato::BitBuffer& out, ashiato::ComponentSerializationContext&) {
        out.write_unsigned_bits(cue.id, 16U);
    }
    static bool deserialize(ashiato::BitBuffer& in, Boom& out, ashiato::ComponentSerializationContext&) {
        out.id = static_cast<std::uint32_t>(in.read_unsigned_bits(16U));
        return true;
    }
    static bool play(ashiato::Registry&, ashiato::Entity entity, const Boom& cue, float late, SyncFrame frame) {
        const bool can_play = cue.id % 11U != 0U;
        cue_log.push_back({entity, "play " + std::to_string(cue.id) + " " + std::to_string(frame) + " " +
                                       std::to_string(bits_of(late)) + (can_play ? " true" : " false")});
        return can_play;
    }
    static bool rollback(ashiato::Registry&, ashiato::Entity entity, const Boom& cue) {
        cue_log.push_back({entity, "undo " + std::to_string(cue.id)});
        return true;
    }
    static void trace(const Boom& cue, SyncTraceStringBuilder& out) { out.append("id=" + std::to_string(cue.id)); }
    static bool equals_cue(const Boom& one, const Boom& other) { return one.id == other.id; }
};

namespace {

using namespace ashiato::sync;
using Mode = ReplicationClientMode;

struct Steps {
    std::uint64_t state;

    std::uint64_t next() {
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        return state;
    }

    std::uint64_t below(std::uint64_t count) { return next() % count; }
};

template <typename T>
T pick(Steps& steps, const std::vector<T>& values) {
    return values[steps.below(values.size())];
}

std::string hex(ashiato::BitBuffer packet) {
    std::string text = std::to_string(packet.bit_size()) + ":";
    char two[3];
    while (packet.remaining_bits() > 0U) {
        const std::size_t bits = std::min<std::size_t>(packet.remaining_bits(), 8U);
        std::snprintf(two, sizeof(two), "%02x", static_cast<unsigned>(packet.read_unsigned_bits(bits)));
        text += two;
    }
    return text;
}

struct Wire {
    std::vector<std::pair<std::uint64_t, ashiato::BitBuffer>> waiting;
    std::uint64_t loss_percent;
    std::uint64_t max_delay;

    void send(Steps& steps, std::uint64_t now, ashiato::BitBuffer packet) {
        const bool lost = steps.below(100U) < loss_percent;
        const std::uint64_t due = now + steps.below(max_delay + 1U);
        if (!lost) {
            waiting.push_back({due, std::move(packet)});
        }
    }

    std::vector<ashiato::BitBuffer> receive(std::uint64_t now) {
        std::vector<ashiato::BitBuffer> due;
        std::vector<std::pair<std::uint64_t, ashiato::BitBuffer>> later;
        for (auto& [time, packet] : waiting) {
            if (time <= now) {
                due.push_back(std::move(packet));
            } else {
                later.push_back({time, std::move(packet)});
            }
        }
        waiting.swap(later);
        return due;
    }
};

struct Game {
    ashiato::Registry registry;
    std::vector<ashiato::Entity> tags;
    std::vector<SyncArchetypeId> archetypes;
};

void define_game(Game& game) {
    ashiato::Registry& registry = game.registry;
    register_components(registry);
    const ashiato::Entity motion = register_sync_component<Motion>(registry, "Motion");
    const ashiato::Entity push = register_sync_component<Push>(registry, "Push");
    const ashiato::Entity label = register_sync_component<Label>(registry, "Label");
    const ashiato::Entity link = register_sync_component<Link>(registry, "Link");
    const ashiato::Entity owner = register_sync_component<NetworkOwner>(registry, "NetworkOwner");
    set_fractional_tick_sampled(registry, motion);
    game.tags = {registry.register_tag("Red"), registry.register_tag("Blue")};
    const auto all = ReplicationAudience::All;
    game.archetypes.push_back(define_archetype(
        registry, SyncArchetypeDesc{"Mover",
                                    {{game.tags[0], all}, {game.tags[1], all}},
                                    {{motion, all, ComponentInterpolation::Interpolate}, {push, all}, {owner, all}}}));
    game.archetypes.push_back(define_archetype(registry, "Drifter", {{motion, all}, {label, all}}));
    game.archetypes.push_back(define_archetype(registry, "Pointer", {{link, all}, {label, all}}));
    set_client_input_component<Push>(registry);
    register_sync_cue<Boom>(registry, "Boom");
}

template <typename Job>
void simulate_by(Job&& job) {
    job.single_thread().template optional<const Push>().each([](auto& view, ashiato::Entity entity, Motion& motion,
                                                             const SyncSettings& settings, const FrameInfo& info,
                                                             CueDispatcher& cues) {
        const Push* push = view.template try_get<const Push>();
        motion.v = (motion.v + (push != nullptr ? push->push : 0)) % 50;
        motion.x += motion.v;
        if (motion.x > 5000) {
            motion.x -= 10000;
        }
        if (motion.x < -5000) {
            motion.x += 10000;
        }
        motion.y += 1;
        if ((static_cast<std::int32_t>(info.frame) + motion.y) % 17 == 0) {
            cues.emit(settings, info, entity, Boom{static_cast<std::uint32_t>(motion.y & 0xffff)}, 0.2f, false);
        }
    });
}

Mode mode_from(std::uint64_t choice, SyncArchetypeId archetype) {
    if (choice == 0U || (choice == 2U && archetype.value == 2U)) {
        return Mode::Snap;
    }
    return choice == 1U ? Mode::BufferedInterpolation : Mode::Predict;
}

const char* name_of(Mode mode) {
    return mode == Mode::Snap ? "Snap" : mode == Mode::Predict ? "Predicted" : "Buffered";
}

const char* name_of(ReplicationClientConnectionState state) {
    switch (state) {
    case ReplicationClientConnectionState::Connecting: return "Connecting";
    case ReplicationClientConnectionState::Accepted: return "Accepted";
    case ReplicationClientConnectionState::Ready: return "Ready";
    case ReplicationClientConnectionState::Rejected: return "Rejected";
    default: return "Disconnected";
    }
}

struct Shown {
    std::uint32_t wire_id;
    std::uint32_t version;
    ashiato::Entity entity;
};

std::vector<Shown> shown_by(ReplicationClient& client, ashiato::Registry& registry) {
    std::vector<ashiato::Entity> entities;
    registry.view<const Motion>().each([&](ashiato::Entity entity, const Motion&) { entities.push_back(entity); });
    registry.view<const Label>().each([&](ashiato::Entity entity, const Label&) {
        if (!registry.contains<Motion>(entity)) {
            entities.push_back(entity);
        }
    });
    std::vector<Shown> shown;
    for (const ashiato::Entity entity : entities) {
        const ClientEntityNetworkId id = client.client_entity_network_id(entity);
        shown.push_back({client_entity_network_id_wire_id(id), client_entity_network_id_version(id), entity});
    }
    std::sort(shown.begin(), shown.end(), [](const Shown& one, const Shown& other) {
        return std::tie(one.wire_id, one.version) < std::tie(other.wire_id, other.version);
    });
    return shown;
}

void print_client(ReplicationClient& client, Game& game) {
    ashiato::Registry& registry = game.registry;
    const auto stats = client.observability_stats();
    const std::string buffered = client.has_applied_buffered_frame()
        ? "Some(" + std::to_string(client.last_applied_buffered_frame()) + ")"
        : "None";
    std::printf("client buffered=%s predicted=%u target=%llu lag=%u lead=%u bad=%llu cut=%llu/%llu dropped=%llu\n",
                buffered.c_str(), client.predicted_frame(), bits_of(client.fractional_tick_target_frame()),
                client.timing_stats().current_buffered_frame_lag, client.timing_stats().current_prediction_lead_frames,
                static_cast<unsigned long long>(stats.server_packet_warnings),
                static_cast<unsigned long long>(stats.input_packets_truncated),
                static_cast<unsigned long long>(stats.input_frames_truncated),
                static_cast<unsigned long long>(client.timing_stats().dropped_input_frames));
    for (const Shown& shown : shown_by(client, registry)) {
        const ashiato::Entity entity = shown.entity;
        std::printf("  %u: %s", shown.wire_id, name_of(client.entity_mode(client.client_entity_network_id(entity))));
        if (const Motion* motion = registry.try_get<Motion>(entity)) {
            std::printf(" at %d %d %d", motion->x, motion->y, motion->v);
        }
        if (const Push* push = registry.try_get<Push>(entity)) {
            std::printf(" push %d", push->push);
        }
        if (const Label* label = registry.try_get<Label>(entity)) {
            std::printf(" label %u", label->value);
        }
        if (const NetworkOwner* owner = registry.try_get<NetworkOwner>(entity)) {
            std::printf(" of %u", static_cast<unsigned>(owner->client));
        }
        if (const Link* link = registry.try_get<Link>(entity)) {
            EntityReference to = link->to;
            const std::uint32_t named = client_entity_network_id_wire_id(to.client_entity_network_id);
            const EntityReferenceStatus status = client.resolve_entity_reference(to);
            std::printf(" to %u %s", named,
                        named == 0U                                  ? "nothing"
                            : status == EntityReferenceStatus::Alive     ? "alive"
                            : status == EntityReferenceStatus::Destroyed ? "gone"
                                                                         : "pending");
        }
        for (const ashiato::Entity tag : game.tags) {
            std::printf("%s", registry.has(entity, tag) ? " +" : " -");
        }
        std::printf("\n");
    }
}

void print_display(ReplicationClient& client, Game& game) {
    using Source = FractionalTickSample::Source;
    std::vector<std::tuple<std::uint32_t, std::uint32_t, std::string>> lines;
    for (const FractionalTickSample& sample : client.fractional_tick_frame(game.registry).entities) {
        const char* source = sample.source == Source::PreviousSample ? "previous"
            : sample.source == Source::LatestBuffered                ? "latest"
            : sample.source == Source::Buffered                      ? "buffered"
            : sample.source == Source::Predicted                     ? "predicted"
                                                                     : "live";
        Motion motion;
        std::string value = "none";
        if (sample.try_get_sampled_value(game.registry, motion)) {
            value = std::to_string(motion.x) + " " + std::to_string(motion.y) + " " + std::to_string(motion.v);
        }
        lines.push_back({client_entity_network_id_wire_id(sample.client_entity_network_id),
                         client_entity_network_id_version(sample.client_entity_network_id),
                         std::string(source) + " " + std::to_string(sample.frame) + " " +
                             std::to_string(bits_of(sample.alpha)) + " " + value});
    }
    std::sort(lines.begin(), lines.end());
    for (const auto& [wire_id, version, line] : lines) {
        std::printf("  shows %u: %s\n", wire_id, line.c_str());
    }
}

// The names of the client's entities, which outlive them. Their indices depend on the order in which entities that go in
// the same frame make room for others.
struct Names {
    std::map<std::uint64_t, std::string> names;

    void learn(const std::vector<Shown>& entities) {
        for (const Shown& shown : entities) {
            names[shown.entity.value] = std::to_string(shown.wire_id);
        }
    }

    std::string of(ashiato::Entity entity) const {
        const auto found = names.find(entity.value);
        return found == names.end() ? "?" : found->second;
    }
};

struct Server {
    Game game;
    std::vector<ashiato::Entity> made;
    std::vector<ashiato::BitBuffer> sent;
};

void make_entity(Server& server, Steps& steps, std::int32_t value) {
    ashiato::Registry& registry = server.game.registry;
    const std::uint32_t kind = static_cast<std::uint32_t>(value) % 3U;
    const ashiato::Entity entity = registry.create();
    server.made.push_back(entity);
    if (kind != 2U) {
        registry.add<Motion>(entity, Motion{value, value % 7, value % 9});
    }
    if (kind != 0U) {
        registry.add<Label>(entity, Label{static_cast<std::uint32_t>(value)});
    }
    if (kind == 0U) {
        registry.add<Push>(entity, Push{0});
        registry.add<NetworkOwner>(entity, NetworkOwner{static_cast<ClientId>(steps.below(3U) == 0U ? 2 : 1)});
    }
    if (kind == 2U) {
        Link link;
        link.to.entity = server.made[steps.below(server.made.size())];
        registry.add<Link>(entity, link);
    }
    registry.add<Replicated>(entity, Replicated{server.game.archetypes[kind]});
}

void disturb(Server& server, Steps& steps, std::int32_t value) {
    ashiato::Registry& registry = server.game.registry;
    const ashiato::Entity entity = server.made[steps.below(server.made.size())];
    const std::uint64_t what = steps.below(8U);
    if (!registry.alive(entity)) {
        return;
    }
    if (what <= 2U) {
        if (registry.contains<Motion>(entity)) {
            registry.write<Motion>(entity).v += value % 40;
        }
    } else if (what == 3U) {
        if (registry.contains<Label>(entity)) {
            registry.write<Label>(entity).value = static_cast<std::uint32_t>(value);
        }
    } else if (what == 4U) {
        if (registry.contains<Push>(entity)) {
            const ashiato::Entity tag = server.game.tags[static_cast<std::size_t>(value) % 2U];
            if (value % 3 == 0) {
                registry.remove_tag(entity, tag);
            } else {
                registry.add_tag(entity, tag);
            }
        }
    } else if (what == 5U) {
        if (registry.contains<Link>(entity)) {
            registry.write<Link>(entity).to.entity = server.made[static_cast<std::size_t>(value) % server.made.size()];
        }
    } else if (what == 6U) {
        if (value % 2 == 0) {
            registry.remove<Label>(entity);
        } else if (registry.contains<Link>(entity)) {
            registry.add<Label>(entity, Label{static_cast<std::uint32_t>(value)});
        }
    } else {
        registry.destroy(entity);
    }
}

struct RolledBack {
    SyncFrame to;
    SyncFrame until;
    std::vector<ashiato::Entity> entities;
};

void print_happenings(const Names& names, std::vector<RolledBack>& rollbacks) {
    std::vector<std::string> lines;
    for (const Happening& happening : std::exchange(cue_log, {})) {
        lines.push_back(names.of(happening.entity) + " " + happening.text);
    }
    std::sort(lines.begin(), lines.end());
    for (const std::string& line : lines) {
        std::printf("  cue %s\n", line.c_str());
    }
    for (const RolledBack& rolled : std::exchange(rollbacks, {})) {
        std::vector<std::string> entities;
        for (const ashiato::Entity entity : rolled.entities) {
            entities.push_back(names.of(entity));
        }
        std::sort(entities.begin(), entities.end());
        std::printf("  back to %u until %u:", rolled.to, rolled.until);
        for (const std::string& entity : entities) {
            std::printf(" %s", entity.c_str());
        }
        std::printf("\n");
    }
}

ashiato::BitBuffer bad_packet(Steps& steps, const std::vector<ashiato::BitBuffer>& packets) {
    ashiato::BitBuffer bad;
    if (packets.empty() || steps.below(3U) == 0U) {
        bad.write_unsigned_bits(std::vector<std::uint64_t>{0, 1, 6, 7}[steps.below(4U)], 3U);
        const std::uint64_t bytes = steps.below(12U);
        for (std::uint64_t i = 0; i < bytes; ++i) {
            bad.write_unsigned_bits(steps.below(256U), 8U);
        }
        return bad;
    }
    ashiato::BitBuffer whole = packets[0];
    const std::uint64_t count = steps.below(whole.bit_size());
    for (std::uint64_t i = 0; i < count; ++i) {
        bad.write_unsigned_bits(whole.read_unsigned_bits(1U), 1U);
    }
    return bad;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) {
        std::fprintf(stderr, "usage: driver SEED STEPS [trace]\n");
        return 2;
    }
    Steps steps{(std::strtoull(argv[1], nullptr, 10) * 0x9e3779b97f4a7c15ULL) | 1ULL};
    const std::uint64_t count = std::strtoull(argv[2], nullptr, 10);

    ReplicationServerOptions options;
    options.protocol.max_pending_packet_acks_per_client = pick<std::size_t>(steps, {255, 4095});
    options.bandwidth_limit_bytes_per_tick = pick<std::size_t>(steps, {300, 2000, 100000});
    options.mtu_bytes = pick<std::size_t>(steps, {150, 1200});
    options.logging.level = LogLevel::Off;
    const bool connects = steps.below(2U) == 0U;
    ReplicationClientOptions client_options;
    client_options.network.protocol = options.protocol;
    client_options.logging.level = LogLevel::Off;
    if (connects) {
        client_options.session.connect_token = "hello";
    } else {
        client_options.session.local_client = 1;
    }
    client_options.network.mtu_bytes = pick<std::size_t>(steps, {20, 60, 1200});
    client_options.prediction.rollback_policy =
        steps.below(2U) == 0U ? ReplicationRollbackPolicy::All : ReplicationRollbackPolicy::OnlyAffected;
    client_options.buffered.auto_buffered_frame_lag = steps.below(2U) == 0U;
    client_options.prediction.auto_lead_frames = steps.below(2U) == 0U;
    client_options.buffered.buffered_frame_lag = 2U + static_cast<SyncFrame>(steps.below(6U));
    client_options.prediction.lead_frames = 1U + static_cast<SyncFrame>(steps.below(6U));
    client_options.prediction.input_buffer_capacity_frames = pick<std::size_t>(steps, {32, 64});
    client_options.clock.max_fixed_steps_per_tick = pick<std::uint32_t>(steps, {0, 0, 3});
    const std::uint64_t modes = steps.below(5U);
    const std::uint64_t loss_percent = pick<std::uint64_t>(steps, {0, 5, 30});
    const std::uint64_t max_delay = pick<std::uint64_t>(steps, {0, 3, 12});
    std::printf("mtu=%zu/%zu modes=%llu loss=%llu delay=%llu\n", options.mtu_bytes, client_options.network.mtu_bytes,
                static_cast<unsigned long long>(modes), static_cast<unsigned long long>(loss_percent),
                static_cast<unsigned long long>(max_delay));

    Server world;
    define_game(world.game);
    simulate_by(world.game.registry.job<Motion, const SyncSettings, const FrameInfo, CueDispatcher>(0));
    options.transport = [&](PeerId, const ashiato::BitBuffer& packet) { world.sent.push_back(packet); };
    ReplicationServer server(world.game.registry, options);

    Game local;
    define_game(local);
    std::vector<ashiato::BitBuffer> client_sent;
    std::vector<RolledBack> rollbacks;
    Names names;
    client_options.entities.mode_selector = [&](const ReplicatedEntityUpdateView& update) {
        Motion motion;
        const std::uint64_t y =
            update.try_get(local.registry, motion) ? static_cast<std::uint64_t>(static_cast<std::int64_t>(motion.y)) : 0U;
        const std::uint64_t chosen = (y + client_entity_network_id_wire_id(update.client_entity_network_id) +
                                      (update.has_tag(local.registry, local.tags[0]) ? 1U : 0U)) %
            3U;
        return mode_from(modes < 3U ? modes : chosen, update.archetype);
    };
    // Rattle's client has no one to tell while it is being made.
    bool is_made = false;
    client_options.connection_event_handler = [&](const ReplicationClientConnectionEvent& event) {
        if (!is_made) {
            return;
        }
        std::printf("  now %s as %u\n", name_of(event.current), static_cast<unsigned>(event.client));
    };
    client_options.rollback_prepared_handler = [&](ashiato::Registry&,
                                                   const ReplicationClientRollbackPreparedEvent& event) {
        rollbacks.push_back({event.rollback_frame, event.resim_end_frame, event.resimulated_entities});
    };
    ReplicationClient client(local.registry, client_options);
    is_made = true;
    simulate_by(client.simulation_job<Motion, const SyncSettings, const FrameInfo, CueDispatcher>(local.registry, 0));
    std::vector<std::string> traced;
    SyncTracer tracer({[&](const SyncTraceEvent& event) { traced.push_back(difftest::line_of(event)); }});
    tracer.set_frame_data_enabled(true);
    tracer.set_packet_logs_enabled(true);
    tracer.set_serialization_payloads_enabled(true);
    if (argc == 4) {
        server.set_tracer(&tracer);
        client.set_tracer(&tracer);
    }
    if (!connects) {
        server.add_client(1);
    }
    Wire down{{}, loss_percent, max_delay};
    Wire up{{}, loss_percent, max_delay};

    for (std::uint64_t now = 0; now < count; ++now) {
        std::printf("step %llu\n", static_cast<unsigned long long>(now));
        const auto value = static_cast<std::int32_t>(steps.below(2000U));
        const std::uint64_t op = world.made.empty() ? 0U : steps.below(40U);
        if (op <= 2U) {
            make_entity(world, steps, value);
        } else if (op <= 9U) {
            disturb(world, steps, value);
        } else if (op <= 14U) {
            client.set_input(local.registry, Push{value % 7 - 3});
        } else if (op <= 16U) {
            const std::vector<Shown> shown = shown_by(client, local.registry);
            if (!shown.empty()) {
                const Shown& picked = shown[steps.below(shown.size())];
                const ClientEntityNetworkId id = client.client_entity_network_id(picked.entity);
                const bool points = local.registry.contains<Link>(picked.entity);
                const Mode mode = mode_from(static_cast<std::uint64_t>(value) % 3U, SyncArchetypeId{points ? 2U : 0U});
                std::printf("  sets %u to %s\n", picked.wire_id, name_of(mode));
                client.set_entity_mode(local.registry, id, mode);
            }
        }

        for (ashiato::BitBuffer& packet : up.receive(now)) {
            server.receive_packet(1U, std::move(packet));
        }
        const double seconds = pick<double>(steps, {1.0, 1.0, 1.0, 1.0, 1.0, 0.5, 2.25}) * (1.0 / 60.0);
        server.tick(world.game.registry, seconds);
        for (ashiato::BitBuffer& packet : std::exchange(world.sent, {})) {
            std::printf("  server sends %s\n", hex(packet).c_str());
            down.send(steps, now, std::move(packet));
        }

        std::vector<ashiato::BitBuffer> arrived = down.receive(now);
        if (steps.below(30U) == 0U) {
            client.receive_packet(bad_packet(steps, arrived));
        }
        for (ashiato::BitBuffer& packet : arrived) {
            client.receive_packet(std::move(packet));
        }
        const double hitch = pick<double>(steps, {1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 0.0, 1.5, 4.0});
        client.tick(local.registry, seconds * hitch);
        // Now and then the client's packets wait for the next step, so that some carry the inputs of several.
        if (steps.below(5U) != 0U) {
            for (ashiato::BitBuffer& packet : client.drain_packets()) {
                std::printf("  sends %s\n", hex(packet).c_str());
                client_sent.push_back(std::move(packet));
            }
        }
        for (ashiato::BitBuffer& packet : std::exchange(client_sent, {})) {
            up.send(steps, now, std::move(packet));
        }
        names.learn(shown_by(client, local.registry));
        print_happenings(names, rollbacks);
        print_client(client, local);
        if (steps.below(4U) != 0U) {
            print_display(client, local);
        }
        for (const std::string& line : std::exchange(traced, {})) {
            std::printf("%s\n", line.c_str());
        }
    }
    return 0;
}
