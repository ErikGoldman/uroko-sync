// The C++ side of the replay's differential test: the same steps as `src`, with the same files and prints. `run.py` says
// how to build it.
#include "benchmark_helpers.hpp"

#include "ashiato/sync/replay_streamer.hpp"
#include "ashiato/sync/replay_writer.hpp"
#ifdef ASHIATO_SYNC_ENABLE_TRACING
#include "../../cpp/trace_lines.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct Target {
    ashiato::sync::EntityReference target;
};

struct Ping {
    std::uint32_t id = 0;
};

struct Point {
    ashiato::sync::EntityReference at;
};

ashiato::sync::EntityReferenceContext& references_of(ashiato::ComponentSerializationContext& context) {
    return *static_cast<ashiato::sync::EntityReferenceContext*>(context.userContext);
}

}  // namespace

template <>
struct ashiato::sync::SyncComponentTraits<Target> {
    using Quantized = Target;
    static constexpr bool references_entities = true;

    static void quantize(const Target& value, Quantized& out) { out = value; }
    static Target dequantize(const Quantized& value) { return value; }
    static void serialize(const Quantized*, const Quantized& current, ashiato::BitBuffer& out,
                          ashiato::ComponentSerializationContext& context) {
        (void)write_entity_reference(out, current.target, references_of(context));
    }
    static bool deserialize(ashiato::BitBuffer& in, const Quantized*, Quantized& out,
                            ashiato::ComponentSerializationContext& context) {
        return read_entity_reference(in, references_of(context), out.target);
    }
};

template <>
struct ashiato::sync::SyncCueTraits<Ping> {
    static void serialize(const Ping& cue, ashiato::BitBuffer& out, ashiato::ComponentSerializationContext&) {
        out.write_unsigned_bits(cue.id, 16U);
    }
    static bool deserialize(ashiato::BitBuffer& in, Ping& out, ashiato::ComponentSerializationContext&) {
        out.id = static_cast<std::uint32_t>(in.read_unsigned_bits(16U));
        return true;
    }
    static bool play(ashiato::Registry&, ashiato::Entity, const Ping&, float, SyncFrame) { return true; }
    static bool rollback(ashiato::Registry&, ashiato::Entity, const Ping&) { return true; }
    static bool equals_cue(const Ping& left, const Ping& right) { return left.id == right.id; }
};

template <>
struct ashiato::sync::SyncCueTraits<Point> {
    static constexpr bool references_entities = true;

    static void serialize(const Point& cue, ashiato::BitBuffer& out, ashiato::ComponentSerializationContext& context) {
        (void)write_entity_reference(out, cue.at, references_of(context));
    }
    static bool deserialize(ashiato::BitBuffer& in, Point& out, ashiato::ComponentSerializationContext& context) {
        return read_entity_reference(in, references_of(context), out.at);
    }
    static bool play(ashiato::Registry&, ashiato::Entity, const Point&, float, SyncFrame) { return true; }
    static bool rollback(ashiato::Registry&, ashiato::Entity, const Point&) { return true; }
    static bool equals_cue(const Point&, const Point&) { return true; }
};

namespace {

using namespace ashiato::sync;
using namespace ashiato::sync::benchmarks;

struct Steps {
    explicit Steps(std::uint64_t seed) : state((seed * 0x9e3779b97f4a7c15ULL) | 1ULL) {}

    std::uint64_t state;

    std::uint64_t next() {
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        return state;
    }

    std::uint64_t below(std::uint64_t count) { return next() % count; }

    std::uint32_t one_of(const std::vector<std::uint32_t>& choices) { return choices[below(choices.size())]; }
};

struct Made {
    ashiato::Entity entity;
    std::size_t kind = 0;
};

struct Setup {
    ashiato::Registry registry;
    std::vector<ashiato::Entity> tags;
    std::vector<SyncArchetypeId> archetypes;
    SyncCueTypeId ping = 0;
};

void set_up(Setup& setup) {
    ashiato::Registry& registry = setup.registry;
    register_components(registry);
    // The components, in the order in which the Rattle driver has them.
    const std::vector<ashiato::Entity> components{
        register_sync_component<Position>(registry, "Position"),
        register_sync_component<Health>(registry, "Health"),
        register_sync_component<DeltaPosition>(registry, "DeltaPosition"),
        register_sync_component<LargePayload>(registry, "LargePayload"),
        register_sync_component<TinyFlags>(registry, "TinyFlags"),
        register_sync_component<Target>(registry, "Target")};
    // In place of the archetype by which the Rattle driver sets the order.
    define_archetype(registry, "Unused", {{components[0], ReplicationAudience::All}});
    setup.archetypes.push_back(define_archetype(
        registry, "Actor", {{components[0], ReplicationAudience::All}, {components[1], ReplicationAudience::Owner}}));
    const TaggedSchema tagged = define_tagged_archetype(registry, 5);
    setup.archetypes.push_back(tagged.archetype);
    setup.tags = tagged.tags;
    setup.archetypes.push_back(define_archetype(
        registry, "DeltaTiny", {{components[2], ReplicationAudience::All}, {components[4], ReplicationAudience::All}}));
    setup.archetypes.push_back(define_archetype(
        registry, "LargeOwner",
        {{components[3], ReplicationAudience::All}, {components[1], ReplicationAudience::Owner}}));
    setup.archetypes.push_back(
        define_archetype(registry, "TargetActor", {{components[5], ReplicationAudience::All}}));
    setup.ping = register_sync_cue<Ping>(registry, "Ping");
    register_sync_cue<Point>(registry, "Point");
}

/// A game chooses this first of all, so that a player that has the seed can choose the same.
std::uint32_t choose_network_id_bits(Steps& steps) { return steps.one_of({2, 11, 11, 11}); }

// ---- Recording

void fill(Setup& setup, const std::vector<Made>& made, std::size_t recorded, Made what, std::int32_t value) {
    ashiato::Registry& registry = setup.registry;
    if (what.kind <= 1U) {
        registry.add<Position>(what.entity, Position{static_cast<float>(value), static_cast<float>(value) + 1.0f});
        if (what.kind == 0U) {
            registry.add<Health>(what.entity, Health{value});
        }
    } else if (what.kind == 2U) {
        registry.add<DeltaPosition>(what.entity, DeltaPosition{value, value + 1});
        registry.add<TinyFlags>(what.entity, TinyFlags{static_cast<std::uint8_t>(value & 15)});
    } else if (what.kind == 3U) {
        LargePayload payload;
        for (std::size_t i = 0; i < LargePayload::value_count; ++i) {
            payload.values[i] = value + static_cast<std::int32_t>(i);
        }
        registry.add<LargePayload>(what.entity, payload);
        registry.add<Health>(what.entity, Health{value});
    } else {
        Target target;
        if (recorded != 0U) {
            target.target.entity = made[static_cast<std::size_t>(value) % recorded].entity;
        }
        registry.add<Target>(what.entity, target);
    }
}

void strip(ashiato::Registry& registry, Made what) {
    if (what.kind == 0U || what.kind == 3U) {
        registry.remove<Health>(what.entity);
    } else if (what.kind == 1U) {
        registry.remove<Position>(what.entity);
    } else if (what.kind == 2U) {
        registry.remove<TinyFlags>(what.entity);
    }
}

template <typename Cue>
void emit(ashiato::Registry& registry, SyncFrame frame, ashiato::Entity entity, const Cue& cue, std::size_t number) {
    const std::vector<float> seconds{0.0f, 0.25f, 0.5f, 1.0f, 10.0f};
    registry.write<CueDispatcher>().emit(registry.get<SyncSettings>(), frame, entity, cue,
                                         seconds[number % seconds.size()], number % 3U == 0U);
}

std::vector<ReplicationReplayFrame> record(std::uint64_t seed, std::size_t count, bool traced) {
    Steps steps(seed);
    Setup setup;
    set_up(setup);
    ashiato::Registry& registry = setup.registry;
    ReplicationServerOptions options;
    options.logging.level = LogLevel::Off;
    options.protocol.network_entity_id_tier0_bits = choose_network_id_bits(steps);
    options.max_fixed_steps_per_tick = steps.one_of({0, 2});
    std::vector<ReplicationReplayFrame> frames;
    bool has_new = false;
    ReplicationReplayWriterOptions writer_options;
    writer_options.full_frame_interval_frames = steps.one_of({0, 1, 7, 60});
    writer_options.write_interval_frames = steps.one_of({0, 1, 3, 4});
    writer_options.write = [&](ReplicationReplayFrame frame) {
        frames.push_back(std::move(frame));
        has_new = true;
    };
#ifdef ASHIATO_SYNC_ENABLE_TRACING
    SyncTracer tracer({[](const SyncTraceEvent& event) { std::printf("%s\n", difftest::line_of(event).c_str()); }});
    tracer.set_serialization_payloads_enabled(true);
    writer_options.serialization_tracer = traced ? &tracer : nullptr;
#else
    if (traced) {
        std::fprintf(stderr, "this driver was built without tracing\n");
        std::exit(2);
    }
#endif
    ReplicationReplayWriter writer(writer_options);
    ReplicationServer server(registry, options);
    writer.attach(server);
    std::vector<Made> made;
    std::size_t recorded = 0;

    for (std::size_t step = 0; step < count; ++step) {
        const std::uint64_t op = made.empty() ? 0U : steps.below(24U);
        const auto value = static_cast<std::int32_t>(steps.below(2000U));
        const auto number = static_cast<std::size_t>(value);
        const std::size_t place = made.empty() ? 0U : steps.below(made.size());
        const auto owner = static_cast<ClientId>(number % 4U);
        if (op <= 2U) {
            made.push_back(Made{registry.create(), number % 5U});
            const Made what = made.back();
            fill(setup, made, recorded, what, value);
            if (number % 7U == 0U) {
                registry.add<NetworkOwner>(what.entity, NetworkOwner{owner});
            }
            registry.add<Replicated>(what.entity, Replicated{setup.archetypes[what.kind]});
            continue;
        }
        if (op >= 17U) {
            if (op == 17U && value % 10 == 0) {
                server.advance_frame_without_simulating(registry, server.frame() + 1U + static_cast<SyncFrame>(value) / 10U);
            } else {
                const double ticks = std::vector<double>{1.0, 1.0, 1.0, 0.5, 3.25}[steps.below(5U)];
                server.tick(registry, server.options().fixed_dt_seconds * ticks);
            }
            if (has_new) {
                has_new = false;
                recorded = made.size();
            }
            continue;
        }
        const Made what = made[place];
        if (!registry.alive(what.entity)) {
            continue;
        }
        if (op <= 4U) {
            registry.destroy(what.entity);
        } else if (op <= 9U) {
            fill(setup, made, recorded, what, value);
        } else if (op == 10U) {
            registry.add<NetworkOwner>(what.entity, NetworkOwner{owner});
        } else if (op <= 12U) {
            const ashiato::Entity tag = setup.tags[number % setup.tags.size()];
            if (what.kind == 1U && op == 11U) {
                registry.add_tag(what.entity, tag);
            } else if (what.kind == 1U) {
                registry.remove_tag(what.entity, tag);
            }
        } else if (op == 13U) {
            emit(registry, server.frame() + 1U, what.entity, Ping{static_cast<std::uint32_t>(value)}, number);
        } else if (op == 14U) {
            const ashiato::Entity at = made[number % made.size()].entity;
            emit(registry, server.frame() + 1U, what.entity, Point{EntityReference{at}}, number);
        } else if (op == 15U) {
            registry.remove<Replicated>(what.entity);
        } else {
            strip(registry, what);
        }
    }
    return frames;
}

// ---- Playing

std::string reference_text(const EntityReference& reference) {
    return std::to_string(client_entity_network_id_wire_id(reference.client_entity_network_id)) +
        (reference.entity ? " known" : " unknown");
}

class Showing final : public ServerRegistryDirtyFrameListener {
public:
    explicit Showing(SyncCueTypeId ping) : ping_(ping) {}

    void on_server_registry_dirty_frame(const ServerRegistryDirtyFrame& frame) override {
        std::printf("frame %u\n", frame.frame);
        for (std::size_t i = 0; i < frame.cues.size; ++i) {
            const QueuedSyncCue& cue = frame.cues.data[i];
            const double relevance_frames = std::ceil(
                static_cast<double>(cue.relevance_seconds) / frame.server.options().fixed_dt_seconds);
            ashiato::BitBuffer payload = cue.payload;
            const std::string text = cue.type == ping_
                ? std::to_string(payload.read_unsigned_bits(16U))
                : reference_text(reinterpret_cast<const Point*>(cue.value.data())->at);
            std::printf("  cue %u until %u %s %d %s\n", cue.frame, cue.frame + static_cast<SyncFrame>(relevance_frames),
                        cue.only_replicate_to_owner ? "owner" : "all", cue.type == ping_ ? 0 : 1, text.c_str());
        }
    }

private:
    SyncCueTypeId ping_;
};

std::string entity_text(const Setup& setup, ashiato::Entity entity) {
    const ashiato::Registry& registry = setup.registry;
    std::string text = std::to_string(registry.get<Replicated>(entity).archetype.value);
    for (std::size_t i = 0; i < setup.tags.size(); ++i) {
        if (registry.has(entity, setup.tags[i])) {
            text += " tag" + std::to_string(i);
        }
    }
    if (const auto* position = registry.try_get<Position>(entity)) {
        text += " position " + std::to_string(static_cast<int>(position->x)) + " " +
            std::to_string(static_cast<int>(position->y));
    }
    if (const auto* health = registry.try_get<Health>(entity)) {
        text += " health " + std::to_string(health->value);
    }
    if (const auto* delta = registry.try_get<DeltaPosition>(entity)) {
        text += " delta " + std::to_string(delta->x) + " " + std::to_string(delta->y);
    }
    if (const auto* large = registry.try_get<LargePayload>(entity)) {
        text += " large [";
        for (std::size_t i = 0; i < LargePayload::value_count; ++i) {
            text += (i == 0U ? "" : ", ") + std::to_string(large->values[i]);
        }
        text += "]";
    }
    if (const auto* tiny = registry.try_get<TinyFlags>(entity)) {
        text += " tiny " + std::to_string(tiny->bits);
    }
    if (const auto* target = registry.try_get<Target>(entity)) {
        text += " target " + reference_text(target->target);
    }
    return text;
}

void print_entities(Setup& setup) {
    std::vector<std::string> lines;
    setup.registry.view<const Replicated>().each(
        [&](ashiato::Entity entity, const Replicated&) { lines.push_back(entity_text(setup, entity)); });
    std::sort(lines.begin(), lines.end());
    for (const std::string& line : lines) {
        std::printf("  %s\n", line.c_str());
    }
}

void play(std::uint64_t seed, const std::vector<ReplicationReplayFrame>& frames) {
    Steps recorded_steps(seed);
    Steps steps(seed + 1000000U);
    Setup setup;
    set_up(setup);
    ReplicationServerOptions options;
    options.logging.level = LogLevel::Off;
    options.protocol.network_entity_id_tier0_bits = choose_network_id_bits(recorded_steps);
    if (options.protocol.network_entity_id_tier0_bits != protocol::default_network_entity_id_tier0_bits) {
        throw std::logic_error("the streamer reads references as if network ids had the default width");
    }
    ReplicationServer server(setup.registry, options);
    ReplicationReplayStreamerOptions streamer_options;
    streamer_options.max_frames = steps.one_of({0, 40, 600});
    const auto focus = static_cast<SyncFrame>(steps.below(frames.empty() ? 1U : frames.back().frame + std::uint64_t{1}));
    streamer_options.preroll_frames = steps.one_of({0, 20, 1000});
    streamer_options.tail_frames = steps.one_of({0, 9, 300});
    ReplicationReplayStreamer streamer(streamer_options);
    std::size_t pushed = 0;
    while (pushed < frames.size()) {
        streamer.push_frame(frames[pushed]);
        if (frames[pushed++].frame >= focus) {
            break;
        }
    }
    ReplicationReplayStreamSession session;
    if (!streamer.begin_session(focus, setup.registry, server, session)) {
        std::printf("no session\n");
        return;
    }
    std::printf("starts after %u\n", server.frame());
    Showing showing(setup.ping);
    const auto subscription = server.subscribe_registry_dirty_frame_listener(showing);
    while (streamer.tick_session(session, setup.registry, server)) {
        print_entities(setup);
        if (pushed < frames.size()) {
            streamer.push_frame(frames[pushed++]);
        }
    }
    std::printf("over\n");
}

// ---- Recordings as text, a frame per line: its number, its kind, how many bits it has, and its bytes in hex.

void write_file(const char* path, const std::vector<ReplicationReplayFrame>& frames) {
    std::ofstream file(path);
    char two[3];
    for (const ReplicationReplayFrame& frame : frames) {
        file << frame.frame << ' ' << static_cast<std::uint32_t>(frame.kind) << ' ' << frame.payload.bit_size() << ' ';
        for (const std::uint8_t byte : frame.payload.bytes()) {
            std::snprintf(two, sizeof(two), "%02x", static_cast<unsigned>(byte));
            file << two;
        }
        file << '\n';
    }
}

std::vector<ReplicationReplayFrame> read_file(const char* path) {
    std::ifstream file(path);
    std::vector<ReplicationReplayFrame> frames;
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream fields(line);
        ReplicationReplayFrame frame;
        std::uint32_t kind = 0;
        std::size_t bit_size = 0;
        std::string hex;
        fields >> frame.frame >> kind >> bit_size >> hex;
        frame.kind = static_cast<ReplicationReplayFrameKind>(kind);
        std::vector<std::uint8_t> bytes;
        for (std::size_t i = 0; i + 1U < hex.size(); i += 2U) {
            bytes.push_back(static_cast<std::uint8_t>(std::strtoul(hex.substr(i, 2U).c_str(), nullptr, 16)));
        }
        frame.payload.assign_bytes(std::move(bytes), bit_size);
        frames.push_back(std::move(frame));
    }
    return frames;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 2 ? argv[1] : "";
    const std::uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 0U;
    if (mode == "record" && (argc == 5 || (argc == 6 && std::string(argv[5]) == "trace"))) {
        write_file(argv[4], record(seed, static_cast<std::size_t>(std::strtoull(argv[3], nullptr, 10)), argc == 6));
        return 0;
    }
    if (mode == "play" && argc == 4) {
        try {
            play(seed, read_file(argv[3]));
        } catch (const std::logic_error& error) {
            std::fprintf(stderr, "%s\n", error.what());
            return 3;
        }
        return 0;
    }
    std::fprintf(stderr, "usage: driver record SEED STEPS FILE [trace] | play SEED FILE\n");
    return 2;
}
