// The C++ side of the server's differential test: the same steps as `src/main.rt`, printed the same way. `run.py` says
// how to build it.
#include "benchmark_helpers.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

struct Target {
    ashiato::sync::EntityReference target;
};

struct Ping {
    std::int32_t id = 0;
};

}  // namespace

template <>
struct ashiato::sync::SyncComponentTraits<Target> {
    using Quantized = Target;
    static constexpr bool references_entities = true;

    static void quantize(const Target& value, Quantized& out) { out = value; }
    static Target dequantize(const Quantized& value) { return value; }
    static void serialize(const Quantized*, const Quantized& current, ashiato::BitBuffer& out,
                          ashiato::ComponentSerializationContext& context) {
        auto& references = *static_cast<EntityReferenceContext*>(context.userContext);
        (void)write_entity_reference(out, current.target, references);
    }
    static bool deserialize(ashiato::BitBuffer& in, const Quantized*, Quantized& out,
                            ashiato::ComponentSerializationContext& context) {
        auto& references = *static_cast<EntityReferenceContext*>(context.userContext);
        return read_entity_reference(in, references, out.target);
    }
};

template <>
struct ashiato::sync::SyncCueTraits<Ping> {
    static void serialize(const Ping& cue, ashiato::BitBuffer& out, ashiato::ComponentSerializationContext&) {
        out.write_bits(cue.id, 16U);
    }
    static bool deserialize(ashiato::BitBuffer& in, Ping& out, ashiato::ComponentSerializationContext&) {
        out.id = static_cast<std::int32_t>(in.read_unsigned_bits(16U));
        return true;
    }
    static bool play(ashiato::Registry&, ashiato::Entity, const Ping&, float, SyncFrame) { return true; }
    static bool rollback(ashiato::Registry&, ashiato::Entity, const Ping&) { return true; }
    static bool equals_cue(const Ping& left, const Ping& right) { return left.id == right.id; }
};

namespace {

using namespace ashiato::sync;
using namespace ashiato::sync::benchmarks;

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

std::string hex(ashiato::BitBuffer packet) {
    std::string text = std::to_string(packet.bit_size()) + ":";
    char two[3];
    while (packet.remaining_bits() > 0U) {
        const std::size_t bits = packet.remaining_bits() < 8U ? packet.remaining_bits() : 8U;
        std::snprintf(two, sizeof(two), "%02x", static_cast<unsigned>(packet.read_unsigned_bits(bits)));
        text += two;
    }
    return text;
}

struct World {
    ashiato::Registry registry;
    std::vector<SyncArchetypeId> archetypes;
    std::vector<ashiato::Entity> tags;
    std::vector<ashiato::Entity> made;
    std::vector<std::size_t> kinds;
};

void fill(World& world, ashiato::Entity entity, std::size_t kind, std::int32_t value) {
    ashiato::Registry& registry = world.registry;
    if (kind == 0U || kind == 1U) {
        registry.add<Position>(entity, Position{static_cast<float>(value), static_cast<float>(value) + 1.0f});
        if (kind == 0U) {
            registry.add<Health>(entity, Health{value});
        }
    } else if (kind == 2U) {
        registry.add<DeltaPosition>(entity, DeltaPosition{value, value + 1});
        registry.add<TinyFlags>(entity, TinyFlags{static_cast<std::uint8_t>(value & 15)});
    } else if (kind == 3U) {
        LargePayload payload;
        for (std::size_t i = 0; i < LargePayload::value_count; ++i) {
            payload.values[i] = value + static_cast<std::int32_t>(i);
        }
        registry.add<LargePayload>(entity, payload);
        registry.add<Health>(entity, Health{value});
    } else {
        Target target;
        target.target.entity = world.made[static_cast<std::size_t>(value) % world.made.size()];
        registry.add<Target>(entity, target);
    }
}

ClientId owner_from(std::size_t kind, std::int32_t value) {
    return static_cast<ClientId>(value % (kind == 2U ? 4 : 3));
}

ashiato::BitBuffer input_packet(Steps& steps, std::uint32_t frame) {
    ashiato::BitBuffer packet;
    packet.write_unsigned_bits(7U, 3U);
    packet.write_unsigned_bits(0U, 5U);
    const bool is_full = steps.below(3U) != 0U;
    const auto back = static_cast<std::uint32_t>(steps.below(3U));
    const std::uint32_t baseline = frame > back ? frame - back : 0U;
    packet.write_unsigned_bits(baseline, 32U);
    packet.write_bool(is_full);
    if (is_full) {
        packet.write_unsigned_bits(baseline + 1U, 32U);
    }
    const std::uint64_t count = steps.below(4U);
    packet.write_unsigned_bits(count, 5U);
    for (std::uint64_t i = 0; i < count; ++i) {
        const bool whole = i == 0U && is_full;
        for (int part = 0; part < 2; ++part) {
            packet.write_unsigned_bits(steps.below(whole ? 1000U : 256U), whole ? 32U : 8U);
        }
    }
    return packet;
}

ashiato::BitBuffer connect_packet(const std::string& token) {
    ashiato::BitBuffer packet;
    packet.write_unsigned_bits(2U, 3U);
    packet.write_unsigned_bits(token.size(), 16U);
    for (const char byte : token) {
        packet.write_unsigned_bits(static_cast<unsigned char>(byte), 8U);
    }
    return packet;
}

template <typename Bits, typename Float>
unsigned long long bits_of(Float value) {
    static_assert(sizeof(Bits) == sizeof(Float));
    Bits bits{};
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/// Half of the time none.
void set_adaptive_bandwidth(Steps& steps, ReplicationBandwidthOptions& options) {
    if (steps.below(2U) == 0U) {
        return;
    }
    const std::size_t initial = std::vector<std::size_t>{6000, 30000, 200000}[steps.below(3U)];
    options.enabled = true;
    options.min_bytes_per_second = initial / 4U;
    options.initial_bytes_per_second = initial;
    options.max_bytes_per_second = initial * 3U;
    options.max_burst_bytes = std::vector<std::size_t>{0, 400, 5000}[steps.below(3U)];
    options.transport_overhead_bytes_per_packet = std::vector<std::size_t>{0, 28}[steps.below(2U)];
    options.sample_window_frames = std::vector<SyncFrame>{1, 10, 60}[steps.below(3U)];
    options.loss_decrease_threshold = std::vector<float>{0.02f, 0.3f}[steps.below(2U)];
    options.rtt_inflation_decrease_threshold = std::vector<float>{1.0f, 1.5f, 4.0f}[steps.below(3U)];
}

void print_state(const ReplicationServer& server, const World& world) {
    const auto stats = server.observability_stats();
    std::printf(
        "frame=%u entities=%zu clients=%zu retained=%zu bad=%llu accepted=%llu ready=%llu removed=%llu "
        "timed_out=%llu dropped=%llu\n",
        server.frame(), server.replicated_count(), server.client_count(), server.retained_quantized_frame_count(),
        static_cast<unsigned long long>(stats.client_packet_warnings),
        static_cast<unsigned long long>(stats.client_connects_accepted),
        static_cast<unsigned long long>(stats.clients_ready),
        static_cast<unsigned long long>(stats.clients_removed),
        static_cast<unsigned long long>(stats.clients_timed_out),
        static_cast<unsigned long long>(stats.dropped_fixed_step_frames));
    for (ClientId client = 1; client < 4; ++client) {
        const auto input = server.input_stats(client);
        std::printf(
            "  input %u: %llu %llu %llu %u %u\n", static_cast<unsigned>(client),
            static_cast<unsigned long long>(input.input_frames_applied),
            static_cast<unsigned long long>(input.input_starvation_frames),
            static_cast<unsigned long long>(input.input_reused_frames), input.latest_received_input_frame,
            input.latest_applied_input_frame);
        const auto bandwidth = server.bandwidth_stats(client);
        std::printf(
            "  bandwidth %u: %llu %llu %zu %llu %llu\n", static_cast<unsigned>(client),
            bits_of<std::uint64_t>(bandwidth.target_bytes_per_second), bits_of<std::uint64_t>(bandwidth.available_bytes),
            bandwidth.in_flight_bytes, static_cast<unsigned long long>(bandwidth.delivered_bytes_window),
            bits_of<std::uint32_t>(bandwidth.loss_rate));
    }
    long long moved = 0;
    for (const ashiato::Entity entity : world.made) {
        if (world.registry.alive(entity) && world.registry.contains<DeltaPosition>(entity)) {
            const DeltaPosition& value = world.registry.get<DeltaPosition>(entity);
            moved += static_cast<long long>(value.x) + value.y;
        }
    }
    std::printf("  moved %lld\n", moved);
}

}  // namespace

// Of the eight fates of a packet by the next tick, those that leave it for a later one, and the one that loses it.
constexpr std::uint64_t still_on_its_way = 4U;
constexpr std::uint64_t lost = still_on_its_way;

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: driver SEED STEPS\n");
        return 2;
    }
    Steps steps{(std::strtoull(argv[1], nullptr, 10) * 0x9e3779b97f4a7c15ULL) | 1ULL};
    const std::size_t count = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));

    World world;
    ashiato::Registry& registry = world.registry;
    register_components(registry);
    // The components, in the order in which the Rattle driver has them.
    const std::vector<ashiato::Entity> components{
        register_sync_component<Position>(registry, "Position"),
        register_sync_component<Health>(registry, "Health"),
        register_sync_component<DeltaPosition>(registry, "DeltaPosition"),
        register_sync_component<LargePayload>(registry, "LargePayload"),
        register_sync_component<TinyFlags>(registry, "TinyFlags"),
        register_sync_component<Target>(registry, "Target")};
    ashiato::sync::define_archetype(registry, "Unused", {{components[0], ReplicationAudience::All}});
    const TaggedSchema tagged = define_tagged_archetype(registry, 5);
    world.archetypes.push_back(define_archetype(registry));
    world.archetypes.push_back(tagged.archetype);
    world.tags = tagged.tags;
    const std::vector<SyncArchetypeId> diverse = define_diverse_archetypes(registry);
    world.archetypes.push_back(diverse[1]);
    world.archetypes.push_back(diverse[2]);
    world.archetypes.push_back(
        ashiato::sync::define_archetype(registry, "TargetActor", {{components[5], ReplicationAudience::All}}));
    world.archetypes.push_back(define_delta_archetype(registry));
    set_client_input_component<DeltaPosition>(registry);
    register_sync_cue<Ping>(registry, "Ping");

    const std::uint32_t first_index = ashiato::Registry::entity_index(registry.create());
    std::vector<std::pair<PeerId, ashiato::BitBuffer>> sent;
    ReplicationServerOptions options;
    options.protocol.max_pending_packet_acks_per_client = std::vector<std::size_t>{255, 4095}[steps.below(2U)];
    const std::size_t packet_id_bits = protocol::packet_id_bits(options.protocol);
    options.bandwidth_limit_bytes_per_tick = std::vector<std::size_t>{200, 600, 2000, 100000}[steps.below(4U)];
    options.mtu_bytes = std::vector<std::size_t>{150, 500, 1200}[steps.below(3U)];
    options.entity_replication_decision_interval_frames = static_cast<SyncFrame>(steps.below(5U));
    options.max_budget_refusals_per_client_tick = 1U + steps.below(4U);
    options.idle_client_timeout_seconds = steps.below(4U) == 0U ? 1.0 : 0.0;
    options.max_fixed_steps_per_tick = steps.below(2U) == 0U ? 2U : 0U;
    set_adaptive_bandwidth(steps, options.bandwidth);
    options.logging.level = LogLevel::Off;
    if (steps.below(2U) == 0U) {
        options.entity_replication_decider = [=](ClientId client, EntityReplicationDecisionContext context) {
            const std::uint32_t chosen = (ashiato::Registry::entity_index(context.entity) - first_index + client) % 7U;
            EntityReplicationDecision decision;
            decision.priority = static_cast<float>(chosen);
            if (chosen == 3U) {
                decision.component_mask = 1U;
            }
            return decision;
        };
    }
    options.transport = [&](PeerId peer, const ashiato::BitBuffer& packet) {
        std::printf("  to %llu: %s\n", static_cast<unsigned long long>(peer), hex(packet).c_str());
        sent.push_back({peer, packet});
    };
    ReplicationServer server(registry, options);
    server.add_client(1);
    server.add_client(2);
    server.add_client(3);

    for (std::size_t step = 0; step < count; ++step) {
        const std::uint64_t op = world.made.empty() ? 0U : steps.below(24U);
        const auto value = static_cast<std::int32_t>(steps.below(2000U));
        const auto number = static_cast<std::size_t>(value);
        const std::size_t place = world.made.empty() ? 0U : steps.below(world.made.size());
        if (op <= 2U) {
            const std::size_t kind = number % 5U;
            const ashiato::Entity entity = registry.create();
            world.made.push_back(entity);
            world.kinds.push_back(kind);
            fill(world, entity, kind, value);
            const auto owner = owner_from(kind, value / 5);
            if (owner != 0U) {
                registry.add<NetworkOwner>(entity, NetworkOwner{owner});
            }
            registry.add<Replicated>(entity, Replicated{world.archetypes[kind]});
        } else if (op == 3U) {
            if (registry.alive(world.made[place])) {
                registry.destroy(world.made[place]);
            }
        } else if (op <= 8U) {
            if (registry.alive(world.made[place])) {
                fill(world, world.made[place], world.kinds[place], value);
            }
        } else if (op == 9U) {
            if (registry.alive(world.made[place])) {
                registry.add<NetworkOwner>(world.made[place], NetworkOwner{owner_from(world.kinds[place], value)});
            }
        } else if (op == 10U || op == 11U) {
            const ashiato::Entity tag = world.tags[number % world.tags.size()];
            if (registry.alive(world.made[place]) && world.kinds[place] == 1U) {
                if (op == 10U) {
                    registry.add_tag(world.made[place], tag);
                } else {
                    registry.remove_tag(world.made[place], tag);
                }
            }
        } else if (op == 12U) {
            if (registry.alive(world.made[place])) {
                registry.write<CueDispatcher>().emit(registry.get<SyncSettings>(), server.frame() + 1U,
                                                     world.made[place], Ping{value}, 0.1f, value % 3 == 0);
            }
        } else if (op == 13U) {
            if (registry.alive(world.made[place])) {
                registry.remove<Replicated>(world.made[place]);
            }
        } else if (op == 14U) {
            server.receive_packet(3U, input_packet(steps, server.frame()));
        } else if (op == 15U) {
            server.receive_packet(30U + number % 3U, connect_packet(value % 2 == 0 ? "hello" : ""));
        } else if (op == 16U) {
            ashiato::BitBuffer packet;
            packet.write_unsigned_bits(4U, 3U);
            packet.write_unsigned_bits(4U + number % 3U, 8U);
            server.receive_packet(30U + steps.below(3U), packet);
        } else if (op == 17U) {
            ashiato::BitBuffer packet;
            packet.write_unsigned_bits(5U, 3U);
            packet.write_unsigned_bits(number, 32U);
            server.receive_packet(1U + steps.below(2U), packet);
        } else if (op == 18U) {
            ashiato::BitBuffer packet;
            const std::uint64_t bytes = steps.below(12U);
            for (std::uint64_t i = 0; i < bytes; ++i) {
                packet.write_unsigned_bits(steps.below(256U), 8U);
            }
            server.receive_packet(1U + steps.below(3U), packet);
        } else if (op == 19U) {
            if (value % 20 == 0) {
                const bool removed = server.remove_client(registry, static_cast<ClientId>(value / 20 % 4));
                std::printf("remove %s\n", removed ? "true" : "false");
            } else if (value % 20 == 1) {
                const bool added = server.add_client(static_cast<ClientId>(value / 20 % 5));
                std::printf("add %s\n", added ? "true" : "false");
            }
        } else {
            std::vector<std::pair<PeerId, ashiato::BitBuffer>> packets;
            packets.swap(sent);
            std::stable_sort(packets.begin(), packets.end(),
                             [](const auto& left, const auto& right) { return left.first < right.first; });
            for (const auto& [peer, packet] : packets) {
                const std::uint64_t fate = steps.below(8U);
                if (fate < still_on_its_way) {
                    sent.emplace_back(peer, packet);
                    continue;
                }
                if (fate == lost) {
                    continue;
                }
                ashiato::BitBuffer copy = packet;
                if (copy.read_unsigned_bits(3U) != 0U) {
                    continue;
                }
                (void)copy.read_unsigned_bits(32U);
                const std::uint64_t id = copy.read_unsigned_bits(packet_id_bits);
                ashiato::BitBuffer ack;
                ack.write_unsigned_bits(1U, 3U);
                ack.write_unsigned_bits(1U, 5U);
                ack.write_unsigned_bits(id, packet_id_bits);
                if (steps.below(4U) == 0U) {
                    server.receive_packet(peer, ack);
                } else {
                    server.process_packet(registry, peer, ack);
                }
            }
            std::printf("tick %zu\n", step);
            const double frames = std::vector<double>{1.0, 1.0, 1.0, 0.5, 3.25}[steps.below(5U)];
            server.tick(registry, server.options().fixed_dt_seconds * frames);
            print_state(server, world);
        }
    }
    return 0;
}
