# Uroko Sync's crates

The [repository's README](../README.md) has an overview, a usage example, the architecture and what is proved. This file
is for working on the crates: how they differ from the C++ library they port, how parity with it is checked, and what
the port found along the way. "C++" below is ashiato-sync at commit `5bddfeb` of this repository, the last commit that
has it whole.

## Checking parity with C++

`difftest/cpp/build.sh OUT` takes the C++ library from this repository's history and builds its drivers and benchmarks
into `OUT`. The server and client drivers are built with `difftest/cpp/server_fixes.patch` and `difftest/cpp/fixes.patch`,
which mend the C++ bugs listed below that their difftests would otherwise trip on, and give it the two fields of packets
that differ on purpose. These two and `replay_traced_cpp`
have tracing compiled in.

| Check | Command, from `rattle/` |
|---|---|
| Server packets | `python3 difftest/run.py SERVER_DIFFTEST OUT/server_cpp SEEDS STEPS` |
| Client packets, display and cues | `python3 difftest/run.py CLIENT_DIFFTEST OUT/client_cpp SEEDS STEPS` |
| Traced events | the same, with `trace` after `STEPS`; `run.py` lists what it leaves out of the comparison and why |
| Trace files | `CLIENT_DIFFTEST SEED STEPS trace DIR` also writes both sides' `.ktrace` files, for the C++ reader |
| Replay files | `python3 difftest/replay/run.py REPLAY_DIFFTEST OUT/replay_cpp SEEDS STEPS` |
| Replay payload traces | `python3 difftest/replay/run.py REPLAY_DIFFTEST OUT/replay_traced_cpp SEEDS STEPS trace` |
| Speed | `python3 bench/compare.py SYNC_BENCHMARK OUT/build/benchmarks/ashiato_sync_benchmark RUNS [PART_OF_NAME...]` |
| Allocations, stress | `bench/compare_memory.py` and `bench/compare_stress.py` with the matching C++ programs |

`SERVER_DIFFTEST` and the others are the binaries of `//difftest/server:server_difftest`,
`//difftest/client:client_difftest`, `//difftest/replay:replay_difftest` and `//bench:sync_benchmark`. Build them with
Bazel and run them from where `bazel cquery --output=files` puts them. At the end of the port, every server, client and
traced seed tried was the same (thousands of each), and every replay file and its traced payloads were the C++
writer's, bit for bit.

## C++'s callbacks and listeners

Rattle has no callbacks to register: the program passes a `Host` to each call, and the host's methods are the hooks.

| C++ | Rattle |
|---|---|
| `ReplicationServerOptions::transport`, `ReplicationClient::set_packet_sender` | `Host::send` |
| `ServerRegistryDirtyFrameListener`, subscribed with `subscribe_registry_dirty_frame_listener` | `server::Host::simulated` |
| `ServerFrameBatchListener`, subscribed with `subscribe_frame_batch_listener` | `server::Host::frames_completed` |
| `ReplicationReplayWriterOptions::write` | what `Recorder::record` returns |
| `ReplicationReplayWriter::attach`, `detach` | `Recorder::new`, which subscribes to the server, and `Recorder::stop`; calling `record` or not pauses |
| `ReplicationReplayWriterOptions::serialization_tracer` | `Recorder::with_tracer` |
| `ReplicationClient::tick` without a packet sender, then `drain_packets` | `Client::advance`, then `Client::send` |
| `ReplicationClient::drain_ack_packets` | `Client::send_acks` |

`frames_completed` comes after every client has been sent its updates. A C++ batch listener that subscribed before a
client was added comes before that client's updates. A recorder that pauses still gets what changed meanwhile, which
C++'s writer doesn't (see below), so the replay difftest doesn't pause its recorder.

## Differences from C++

**Both sides**
- Components and cues have static codecs in nested pairs, `(a, (b, ()))`, instead of being registered at run time.
  Each cue codec says how its value is stored as words between the job that emits it and the frame that sends it, as
  C++ stores cues as bytes; there is no `emit_raw`.
- Callbacks are methods of a `Host` that is passed in; warnings and log lines are events that it gets.
- Packet ids have 12 bits by default and their width is an option of its own. In C++ it is that of
  `max_pending_packet_acks_per_client`, 8 bits by default, so a C++ peer has to set that to 4095, or a Rattle one its
  `Protocol` to 8 bits. The difftests run with both widths.
- A destroy has one more bit, the parity of the version of its network id. If it overtakes the whole state of its entity
  and an earlier entity had the same id, the C++ client takes it for that one's destroy and doesn't move on to the next
  version, while the server does (in `tests/stress`,
  `a_destroy_that_overtakes_the_whole_state_of_its_entity_still_moves_the_id_on`).
- A whole state names its archetype in as few bits as tell the schema's archetypes apart, 4 for 10 of them and 7 for 100,
  and not in 32. Both sides find that from their own schemas, which have to be the same already.
- For these two, a C++ end can't talk to a Rattle one. The patches of the difftests' drivers give C++ both.
- Quantizing: step counts of 2^64 and more are refused, a NaN step is 0, `DeltaInt` wraps.

**Server**
- Acknowledgements are taken for the last `max_pending_acks` packets, however many of them are acknowledged already.
  C++ counts only the others, which differs if the number isn't one less than a power of two.
- An entity is sent until the client acknowledges any update since its last change. In C++ each send counts as a change, so
  an entity that changed once is sent in every tick for as long as an acknowledgement takes longer than a tick (Experiment
  15 in `BANDWIDTH_EXPERIMENTS.md`). `server_fixes.patch` mends that.
- A packet that says nothing any more that the server waits for counts as lost only if a later one was acknowledged. In
  C++ it counts as lost at once, although it may be on its way. `server_fixes.patch` mends that too.
- Acknowledging a packet that the server waits for always returns true. In C++ it doesn't if any of its records is out of
  date, which says nothing about the client.
- Sending a state gives up the unacknowledged one of 64, 128, … frames before, whose place it takes in the client's
  history. C++ keeps the last 64 that were sent, however old. If an entity is sent rarely, a late acknowledgement can
  then make a baseline of a state that the client has dropped, and the client refuses every later update of the entity
  (in `tests/stress`, `a_late_ack_of_a_state_that_the_client_has_dropped_does_not_stop_its_entity`).
- An acknowledged destroy is matched by the wire id and version that the packet named. C++ looks for a destroy of the same
  entity that isn't older. If an entity stops to be replicated, starts again and stops again within a round trip, a late
  acknowledgement of the first destroy is then taken for one of the second, which is never sent again, and the client
  keeps the entity for good (in `tests/stress`,
  `a_late_ack_of_a_destroy_says_nothing_of_the_next_destroy_of_the_same_entity`). The difftests don't get there.
- An update packet has at most 65535 records, however large the MTU, as its header counts them in 16 bits. In C++ the
  count wraps around, and Rattle's port panicked (`more_records_than_a_packet_can_count_go_in_two_packets` in
  `tests/server`).
- Options refuse an input capacity of more than 65536 frames.
- Dirty marks are cleared only for the components that some archetype sends.
- No empty update when a component changes that the entity's archetype doesn't send.
- An ack, input or ping from a client that isn't ready is always reported as a bad packet.
- A client that leaves the destruction of more than `ServerOptions::max_pending_destroys` entities unacknowledged is
  removed, with `Event::FellBehind`. In C++ it kept their network ids for ever, and when those ran out the server went
  down for everyone. An entity that a client has no id left for waits for one. More entities than there are ids, about a
  million, are refused when they are replicated.
- The counts of warnings about each peer start again once there are 1024 peers, since anyone can send packets.
- Acknowledging a destroy takes the same time however many are pending.
- Once a destroy doesn't fit the budget, those after it wait for the next tick. C++ goes on through all that are pending,
  for one with a shorter network id that may still fit, so a client that acknowledges none made every tick slower
  (Experiment 44 in `OPTIMIZATION_EXPERIMENTS.md`). The difftests don't get to a case where it differs.
- A baseline is given up once nothing sent of its entity since was acknowledged for 64 frames ("Bugs found on the way").
  A client whose round trip takes longer than that is always sent whole states.
- Clients are flushed in another order. Entities that change in the same frame and have the same priority are sent in
  the order of the archetypes' components, where C++ has that of a hash map.
- No `rediscover_all_replicated_entities`: every change of `Replicated` is seen at the next tick.
- The server's frame never goes back, and each is published once: `publish_frame` panics if it is given an earlier frame
  than the server's, or one that was published. C++ takes both. But an acknowledgement names only the frame, so that of
  a frame's first state would count for its second, and the client would keep the first for good.
- `receive_at_tick` keeps a packet for the next tick and `receive_now` handles it at once. `publish_frame` panics if
  packets wait for a tick, since a server that only publishes frames would never look at them.
- What `flush` sends between `skip_to` and `publish_frame` is of the last frame that was published, for the same reason.
- A client is flushed once in a frame: `flush` does nothing if it is called again. C++ sends once more, but the client
  takes one state of an entity for each frame, so an acknowledgement of the first would count for the second.
- A packet's delivery or loss counts for `BandwidthOptions::sample_window_frames` ticks of the budget. In C++ it counts
  for as many frames of the server that says so. If a replay's server and a live one at a later frame share a budget and
  the live one is quiet, that keeps the samples of both for as long as the replay lasts. Writing `example/killcam` showed
  it.
- Sharing bandwidth: a weight of 0 gets no turn, and each server has one turn in a frame. In C++ those that want more get
  another one, with what others left. Here what a server leaves goes to those after it in the same frame, and those that
  needed more than their part the last time come last. So a server gets what another leaves one frame after that goes
  quiet (`bench/src/sharing_stress.rt`, Experiments 13 and 14 in `BANDWIDTH_EXPERIMENTS.md`). `Sharing` remembers who
  needed more, so each budget has its own.
- `server::Display` replaces `FractionalTickSampler` for a server: fed from `Host::simulated`, it keeps the last two
  frames and interpolates with `Server::frame_fraction`.

**Client**
- `ClientOptions::connected`, for a client that the server's program adds without a handshake, takes the frame that the
  server is at. In C++ such a client starts at frame 0, and one that is added later stays that far behind.
- A component that the server took away is always removed. C++ can leave it behind if it wasn't what changed.
- Predictions, pending rollbacks and displayed frames don't outlive a change of mode or the entity. In C++ they do, and
  cause rollbacks to a frame of another life.
- Switching the mode of a buffered entity that the server has destroyed removes it. In C++ it lives on for ever.
- A wire id that was never seen counts as version 1, and advancing it always gives the next one. In C++ the first
  advance does nothing, so a reference to an entity that is gone can count as pending.
- The tombstones of destroyed entities aren't evicted.
- Which inputs the server has isn't forgotten when `set_input` is called twice before the first frame, and `set_input`
  doesn't bring back the baseline of an acknowledged input that has left the ring. In C++ the second makes the server
  read wrong inputs.
- The input that is recorded for a frame never changes. In C++ it does when the frame comes due after it was recorded
  ahead, as with `max_fixed_steps_per_tick`, or again after the clock went back. If the server had the earlier one, all
  later inputs are read relative to another input than they were written, and the server applies some that the player
  never made (`the_server_only_ever_applies_what_the_player_did` in `tests/client`).
- When the clock goes back so far that the last recorded input is overwritten, acknowledgements go in their own packet.
- Showing a frame of a buffered entity plays its waiting cues of that frame and of earlier ones, and says how late they
  are. C++ plays those of that frame and discards the rest, so a cue is lost if the state of its frame never comes, as
  when the first packet about an entity is lost
  (`a_buffered_cue_of_a_frame_before_the_first_state_that_came_plays_with_that_state`).
- With `RollbackScope::Affected`, each entity is only simulated again in the frames after the one that it goes back to,
  and only its cues of those frames can be taken back. In C++ all are simulated again from the earliest frame that any
  goes back to, so one that goes back less far is simulated too often and is wrong until the server's next state
  (`an_entity_that_goes_back_less_far_than_another_is_not_simulated_too_often` in `tests/client`).
- `roll_back` of a cue can't fail a tick.
- A gap of many frames is clamped to the capacity of the ring, where C++ loops over all of them.
- Displayed components that don't blend errors aren't corrected smoothly, where C++ asserts.
- Played cues older than the delta baseline by 64 frames are forgotten, and at most 64 pings are pending.
- Frame 0 and wire ids that are out of range are refused as malformed.
- An entity is found by its wire id even if the client's own id has changed.
- Starvation is counted from the start, not in a window of 120 frames.
- Options refuse an MTU too small for one acknowledgement, a ring of more than 65536 frames, and clock buffers whose
  capacity isn't a power of two.
- Being connected from the start isn't reported as an event.
- An answer to a connection request that comes when the client is ready changes nothing. In C++ a late acceptance makes
  it `Accepted` again, perhaps with another id, and a late rejection drops it.
- Updates are refused (`PacketProblem::NotAccepted`) until the server has accepted the client. In C++ one makes the
  client ready without an id.
- Simulating again with `RollbackScope::All` puts snapped and buffered entities back to where they are now afterwards.
  In C++ they stay a frame or more in the past until their next state, the frames count twice as due, and buffered
  entities can be destroyed and cues played in the middle of it.
- A displayed sample that is shown again keeps `has_next`, as it keeps the `alpha` that goes with it. C++ clears it.

**Clock, bandwidth, link**
- The clock's options are grouped; two counters that nothing wrote are gone; a range of frames is an `Option`;
  `PacketLoss::new` takes the highest id.
- `predicted_subframe` is never more than 1. In C++ rounding can leave a little more after very many frames at once.
- `begin_tick` never leaves less than 0 bytes. `uniform` follows libstdc++.

**Trace**
- No `BinarySyncTraceWriter`, whose format nothing reads. One writer thread for all files. Errors of files are reported
  by `flush` or `close`. Unknown kinds, roles, modes and sources are errors. An event of 4 GiB is refused.
- The server and the client are generic over a `Tracer` (`NoTrace` by default), not given one at run time. With
  `NoTrace` no tracing code is compiled.
- What a codec writes inside a component or cue is one range of bits, not scopes per field, and the bits of a client's
  inputs are one `inputs` range. The server names the ranges of an update by reading it back (`server/src/dissect.rt`),
  so its hot path knows nothing of tracing.
- Tracing never allocates network ids. In C++ it does, so turning tracing on changes what the C++ server sends.
- Every event about an entity has its mode, and the server's input events have the wire id and archetype when they are
  known. Clock events report the state after inputs were filled in, and the buffered frame after the update.
- `apply_failure=` names a `PacketProblem`, and every update that can't be read is logged, each time it arrives.
  Updates are logged after they are processed. Entity numbers in the server's packet log are Rattle entity bits.
- A component that a state doesn't have is reported removed whenever it is taken off the local entity.

**Replay**
- References to entities that come later in the same frame are found; C++ loses them until the entity's next record.
- An unknown component index, an undecodable cue, id 0 or one over 20 bits, frame 0 and a bad relevance are errors.
- A playback that was paused for so long that the recording dropped frames it hadn't taken goes on from the next full
  frame. C++ plays the changes of the frames that are left, without those of the ones that are gone. The replay
  difftest reports the few seeds that get there as different when played (13 at 400 steps, 18 at 200).
- Pushing a frame that isn't later than the last one starts a new recording. The end frame saturates.
- A component over 65535 bits, or a frame of more than 65535 records, asserts. C++ cuts the frame off there. Changes to a
  component that the archetype doesn't send aren't recorded.
- The recorder subscribes to the server's changes as a client does: the server keeps adding up what changed for it until
  it takes them with `SimulatedFrame::take_changes`, so the frame that it records after a pause has what changed while
  it was paused. Cues that come while it is paused are left out.

## Bugs found on the way

In C++, which the port doesn't have:
- `KTraceDirectoryWriter::flush` can wait for ever; opening a trace in append mode writes a second header mid-file.
- The client keeps a stale baseline for an acknowledged input, leaves buffered entities in limbo after a mode switch,
  leaves components behind, and lets predictions and rollbacks outlive a mode or an entity (see "Client" above).
- Late connection answers undo a ready connection, and a rollback leaves the entities around the predicted ones in the
  past (see "Client" above). The port had both of these too.
- Tracing allocates network ids, so turning it on changes what the server sends.
- Replay playback throws when a full frame has an entity of another archetype in a reused slot; the streamer reads
  references at the default id width; an entity with nothing left writes an uncounted header; a component over 65535
  bits gets a clamped size but is written whole.

In both, fixed here: a replay writer that is detached and attached again writes a delta of what changed in the frames
it was given, so an entity that was created, changed or destroyed while it was detached is missing from the recording,
or kept after it is gone, until it changes again. Writing out what a recording means, for the proofs, showed it. The
recorder now subscribes to the server's changes, as a client does.

In the port, latent, fixed here: `Watch::add` resized an id's sync slots to `archetype + 1`, which shrinks them if they
are longer, so watching an id for an earlier archetype after a later one would stop the later one's changes from being
counted. `Watch::new` goes through the archetypes in order, so it never happened. Proving that every archetype's
components are watched showed it; `add` now only grows the list.

In both, fixed here: an entity that had changed once was sent in every tick, for ever, if its acknowledgement took longer
than a tick, as it does over any network. Each send marked the entity as changed in that frame, so an acknowledgement of
an earlier one was never enough. Stating for a proof that a client catches up, and that the server is quiet then, showed
it. The server difftest couldn't, as it acknowledged every packet before the next tick, and now it doesn't.

In both, made much rarer here: packet ids repeat, and an acknowledgement names a packet only by its id. In C++ the ids
start again after as many packets as the server waits for, 255 by default, so an acknowledgement that comes later than
that counts for a later packet. If the client never got that one, the server encodes against a state the client lacks,
the client refuses every update of the entity, and nothing recovers it. The fuzzer found it. Now something does: if
nothing that was sent of an entity is acknowledged for 64 frames, the server gives up its baseline and sends it whole.
The C++ server does so in the difftests too. Ids now have 12 bits by
default, whatever `ServerOptions::max_pending_acks` is, and an acknowledgement of a packet before the last
`max_pending_acks` is ignored. It is still taken for another's if it comes 4095 packets late or more, which is 8.5
seconds at 8 packets a tick and 60 ticks a second. If the entity doesn't change any more after such an acknowledgement,
the server can't know that the client lacks its last state, which is then missing until it changes. A game that sends
less can choose fewer bits with `Protocol::new`.

## Toolchain issues

- **A cast doesn't truncate.** `n as u32` is only defined if the number fits. A proved crate has to show that, but in an
  unproved one nothing checks it: `(product as u32) < range` for a `u64` product gave wrong results with `o3 = True`. The
  stress benchmarks' `bench/src/random.rt` uses `carrying_mul`. With `#![dialect(Rust)]` a cast truncates, as in Rust.
- The prover doesn't take a `&mut` of a value whose type has a lifetime and two generic types, such as `SimulatedFrame`,
  in a method of a trait ("needs a bound between lifetimes"). `example/killcam` passes the frame on by value, to a method
  that isn't a trait's.
- Under the test runner, `assert!` and `panic!` messages with format arguments print only "panicked"; `expect("literal")` prints its message.

## Suggested Uroko changes

- A registry query that proves a component is ordinary (`IsOrdinary`), and a lemma that `IsKeyOf` implies
  `IsComponent`, would let the server and client drop some run-time `is_component` checks.
- `IsRegistry` could say that no entity with version 0 is alive. Nothing that `show_valid` promises rules out that
  `Entity::default()` is, so replay checks for it before it looks up an entity's archetype.
- `storage` could export its `IndexMap`, a proved map from small numbers to places in a list. `component/src/index_map.rt`
  is a copy of it.

Not worth a change: finding what changed takes a pass over every member of every watched component in each frame
(`server/src/changes.rt`, `each_changed`), but that is cheap (`OPTIMIZATION_EXPERIMENTS.md`, Experiment 43).
