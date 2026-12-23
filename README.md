# Uroko Sync

A library for fixed-tick, predictive networking for online games, written in
[Rattle](https://github.com/anthropics/rattle) on top of the [Uroko](https://github.com/ErikGoldman/Uroko) ECS, and
formally verified. It is a rewrite of the C++ library Ashiato Sync, whose last whole version is commit `5bddfeb` of this
repository; the differential tests and benchmark comparisons build it from there.

A server runs the game in fixed frames and sends each client what has changed of the entities that are replicated to
it, within a bandwidth budget. A client follows each entity in one of three modes:

- **Snap:** it shows each state as soon as it comes.
- **Buffered:** it keeps a few frames and shows the entity a little in the past, interpolated between them, so that
  there is a state for every frame even when packets are late or lost.
- **Predicted:** it simulates the entity ahead of the server from the player's inputs. When the server's state for a
  frame differs from what was predicted, it rolls back to the server's state and simulates the frames since then again.

Besides state, entities emit **cues**: one-off effects such as a sound or a muzzle flash, which are sent beside the
state, played once on each client, and predicted and taken back like state.

What sets it apart:

- **Proved, not just tested.** Every library crate builds only if its proofs check. Each is proved memory safe, free
  of overflow and out-of-bounds access, and total: every function ends and never panics, unless it is marked
  `#[partial]`. Decoding what a peer sends returns a `Result` and is proved never to panic, and each field that is
  written is proved to read back. [What is formally proved](#what-is-formally-proved) says exactly what is and isn't.
- **Codecs with laws.** A component's codec states which bits it writes, with a baseline or without, and proves that
  reading them gives the value back. The library relies on that law rather than on tests of each codec.
- **Checked against the C++ library, bit for bit.** `.ktrace` trace files and replay recordings are the same, and packets
  are but for two fields that save bandwidth and fix a bug (see [below](#wire-compatibility-with-c)). Differential tests
  run both libraries on seeded sessions, C++ with those two fields patched in, and compare every packet.
- **Bandwidth-aware.** Each client has a byte budget, which can adapt to loss and latency. Changed entities are sent by
  priority, as deltas against the last state that the client acknowledged, and a host can decide for each client and
  entity whether to send it, how much weight it gets, and which of its components go.
- **Tracing and replay.** A server or a client can write every event to `.ktrace` files for the trace viewer in
  `tools/trace_viewer`. A recorder keeps what the server's entities did, and a second server can play it back to its
  clients, as a kill cam does.

## Usage

[`rattle/example/src/main.rt`](rattle/example/src/main.rt) is a complete program, proved like the library: a server
and one client in one process, over a simulated link with 30 ms of latency, some jitter and 2% loss. The client
predicts its own player and shows a ball, buffered and interpolated. Run it with `cd rattle && bazel run //example`.
These are its main steps.

Each component has a codec. This one rounds positions to centimetres and, when the receiver has a baseline, sends each
coordinate as its change from the baseline's. The ghost `encoded` says which bits it writes, and `portable` which
values read back as they were written. The build proves that the code keeps to both:

```rust
impl SyncCodec for PositionCodec {
    type Value = Position;
    type Quantized = (u32, u32);
    type Error = ();

    ghost encoded = { λ _ _ baseline position. specs.position_bits baseline position };
    ghost portable = { λ _ position. ltb position.0 (2 ^ 14) && ltb position.1 (2 ^ 14) };

    const INTERPOLATES: bool = true;
    const ROLLS_BACK: bool = true;

    fn serialize<R: References>(
        &self,
        _: Frames,
        baseline: Option<(u32, u32)>,
        current: (u32, u32),
        _: &mut R,
        out: &mut BitBuffer,
    ) {
        match baseline {
            Some(baseline) => {
                write_change(out, baseline.0, current.0);
                write_change(out, baseline.1, current.1);
            }
            None => {
                write_number(out, current.0, COORDINATE_BITS);
                write_number(out, current.1, COORDINATE_BITS);
            }
        }
    }

    // ... quantize, dequantize, deserialize, interpolate, should_roll_back, error_between
}
```

A cue's codec also says how a cue is stored between the job that emits it and the frame that sends it: `Stored` is a
type of words, `stored` and `restored` say how a cue becomes those words and back, and `restores` is the law that
this gives the cue back. `play` shows a cue on a client:

```rust
impl CueCodec for BounceCodec {
    type Value = Bounce;
    type Stored = bool;

    ghost encoded = { λ _ bounce. [ bounce.east ] };
    ghost portable = { λ _ _. true };
    ghost stored = { λ bounce. bounce.east };
    ghost restored = { λ east. record { east = east } };
    ghost restores = { λ _ _. refl };

    // ... serialize, deserialize, store, restore, play, roll_back, same
}
```

Both sides build the same schema: the components as nested pairs of a key and a codec, the cues, and the archetypes,
which say what an entity sends and to whom. Component types are registered before the first tick:

```rust
let mut registry = Registry::new();
let Ok(position) = registry.register::<Position>("Position") else { panic!("Position is taken") };
let Ok(walk) = registry.register::<Walk>("Walk") else { panic!("Walk is taken") };
let Ok(owner) = registry.register::<NetworkOwner>("NetworkOwner") else { panic!("NetworkOwner is taken") };
// ... and `heard`, a singleton in which the cue's `play` notes what it played ...

let components = (
    Entry { key: position.clone(), codec: PositionCodec },
    (Entry { key: walk.clone(), codec: WalkCodec }, (Entry { key: owner.clone(), codec: OwnerCodec }, ())),
);
let cues = (BounceCodec { heard: heard.clone() }, ());
let Ok(mut schema) = Schema::new(&mut registry, owner, components, cues, SECONDS_PER_FRAME) else {
    panic!("the schema's own components are taken");
};
// A player's position is shown between frames. Its walk is the input, and its owner says whose player it is.
let shown = Replicate::to_all(POSITION).interpolated().displayed();
let players = [shown, Replicate::to_all(WALK), Replicate::to_all(OWNER)];
let Ok(player) = schema.define(&registry, "Player", &[], &players) else { panic!("Player is refused") };
// A ball's walk stays on the server, so clients don't simulate balls.
let Ok(ball) = schema.define(&registry, "Ball", &[], &[shown]) else { panic!("Ball is refused") };
schema.set_input(WALK);
```

The game runs in hosts, one for each side. `simulate` runs one frame. On the client it moves only what the client
predicts, and `resimulate` runs a frame again after a rollback. The game's code emits cues into the schema's queue:

```rust
let bounce = CueValue::First(Bounce { east: at_east_wall });
let _ = registry.write_singleton(&keys.emitted).emit::<Cues>(frame, entity, bounce, 0.5, false);
```

The client's host also chooses how to follow each new entity:

```rust
fn choose_mode(&mut self, entity: NewEntity<'_>) -> Option<Mode> {
    Some(if entity.archetype_id == self.keys.player { Mode::Predicted } else { Mode::Buffered })
}
```

The server replicates an entity when it is given an archetype, and an owner says whose inputs move it:

```rust
let mut server = Server::new(&mut server_world, server_schema, ServerOptions::new(Protocol::default()));
let mut serving = Side::new(server_keys.clone(), 1);
// This client needs no handshake: the server adds it, and it knows its id.
if !server.add_client(CLIENT, &mut serving) {
    panic!("the client is there already");
}
let options = ClientOptions::connected(Protocol::default(), CLIENT, server.frame());
let Ok(mut client) = Client::new(&mut client_world, client_schema, options) else { panic!("bad options") };
// ... the server's player and ball get their positions and walks ...
let schema = server.schema();
if !(schema.replicate(&mut server_world, player, server_keys.player)
    && schema.set_owner(&mut server_world, player, CLIENT)
    && schema.replicate(&mut server_world, ball, server_keys.ball))
{
    panic!("the entities are alive");
}
```

Each frame ticks both sides, hands each the packets that its link has delivered, and gives the client the player's
input:

```rust
server.tick(&mut server_world, SECONDS_PER_FRAME, &mut serving);
while let Some(packet) = serving.link.receive(now) {
    client.receive_at_tick(packet);
}
client.set_input(&mut client_world, &WalkCodec, &input_at(frame));
client.tick(&mut client_world, SECONDS_PER_FRAME, &mut playing);
while let Some(packet) = playing.link.receive(now) {
    server.receive_at_tick(CLIENT as PeerId, packet);
}
```

To draw, `update_display` samples every entity for the moment to show, and `display().value` reads a component of a
sample. The example prints where the server has each entity and where the client shows it. The predicted player is
ahead of the server, and the buffered ball is behind it:

```
frame 60: the server has the player at (0, 285) cm and the ball at (300, 200) cm
    the client shows the player at (3, 315) cm (Predicted)
    the client shows the ball at (283, 200) cm (Buffered)
...
client: 214 frames predicted, 0 mispredicted, 0 rollbacks
client played a bounce off the east wall, emitted in frame 60
client played a bounce off the west wall, emitted in frame 180
bytes sent: 4720 by the server, 1891 by the client
```

Treat the replicated components of snap and buffered entities as the server's. A client's writes to them aren't
predictions, and stay until the server changes the component. Use predicted mode for state that the client
simulates, and a component that isn't replicated for what only the client shows.

Entities have other ids on the server and on each client. To send a reference to another entity, store an
`EntityReference` and write it with `write_reference`, which sends what the receiving client calls the entity.

### A kill cam

[`rattle/example/killcam/src/main.rt`](rattle/example/killcam/src/main.rt) records a game and, when a player is shot,
plays the last two seconds to that player again while the live game goes on. Run it with
`bazel run //example/killcam`. It shows how the parts fit together:

- The live server's host gives each frame to a `Recorder`, and keeps what it returns in a `Recording`.
- A `Playback` shows the recording to a second server, in a registry of its own, and the player has a second client for
  it. Packets of both go over one connection, each with the server that it is from or for.
- Both servers send from one budget. `Sharing` gives the replay three bytes of four, and either gets what the other
  leaves.
- The second client asks to connect with `ClientOptions::connecting`, by which it learns what frame its server is at.
  `connected` is for a client that the server's own program adds, and takes the frame that the server is at.
- The replay's server only publishes frames and never ticks, so its packets go to `receive_now`, not `receive_at_tick`.

### A shooter with a kill cam

[`rattle/example/fps`](rattle/example/fps) is a first-person shooter for the terminal: you against three bots, over a
network with 40 ms of latency each way that loses one packet in fifty. When you die, you see the last seconds from your
killer's eyes, while the live game goes on, and then you live again. `rattle/example/fps/play.sh` runs it in a terminal
with 24-bit colours, `play.sh watch` lets a bot play for you, and `bazel run //example/fps -- demo 60` only prints who
shot whom. It has what the examples above leave out:

- **One rule for both sides.** `rules::step` moves soldiers and fires their guns, on the server for all of them and in the
  client for the one that it predicts. Everything is in whole numbers, so the client predicts exactly what the server does.
- **Lag compensation.** The player is shown the others a little in the past. The input says how many frames, and the
  server looks for whom a shot hits among the places of that frame (`hindsight.rt`).
- **Few bits.** A soldier's place is sent as its change, in 22 bits for most steps. When its owner can fire again is sent
  to the owner alone. Nobody is sent an input: it is in the schema, but not in what is replicated of a soldier.
- **Cues that are predicted and cues that aren't.** The player's own `Shot` is seen at once. A `Hit` is the server's to say.
- **A new life is a new entity,** so nothing slides across the map from where a soldier died to where it lives again.

### Proving your own code

The example is proved the same way the library is, and it shows what that takes:

- **A codec proves its laws.** `PositionCodec` states what it writes in `specs/Lib.antt`: each coordinate in 14 bits,
  or, against a baseline, one bit for the direction of the change and then its size, in 6 bits if it is under 64 cm
  and in 14 if not. The tactic proves `serialize` and `write_change` from the contracts of the `wire` functions once
  `append_twice` is in its rule set (`proofs/Lib.antt`), and it proves `read_change` by itself. `deserialize` takes
  `proofs/Codec.antt`, about 100 lines: a lemma that two fields written one after the other read back one after the
  other, and for each `?` that returns early, that its read can't fail when a position was written. Reading `y`
  before `x`, or adding a change that should be taken away, is each refused by the build.
- **Small codecs prove themselves.** `WalkCodec` and `BounceCodec` write a fixed number of bits with `write_number`
  and `write_flag`, and the tactic proves their laws without help.
- **No loop needed an invariant.** `walk_all` copies the walkers out of a `Read` view, which doesn't change during
  that loop, and then moves them one at a time with a function that checks what it needs.
- **What the contracts don't promise is checked at run time.** A host is handed `&mut Registry`, but nothing says that
  it is the registry that the host's keys came from, so `walk_one` and the cue's `play` check `owns` before they use a
  key. `main` checks again after the server has run, since a host may have unregistered a component.
- **Floats go through `MaybeNan`.** An operator on a plain `f32` must be proved not to give a NaN, which the tactic
  can't do for an argument that comes from outside. `between` interpolates in `MaybeNan<f32>`, whose operators allow
  a NaN, and goes back to an integer with `FloatCast`, which saturates.
- **The tactic does the rest.** The hosts, the schema, the quantizing arithmetic and `main` need no written proofs.

## What is formally proved

These library crates are proved when they build: `quantize`, `wire`, `component`, `cue`, `schema`, `record`,
`bandwidth`, `clock`, `trace`, `server`, `client`, `replay`, `link` and `agreement`. Each is `#![total]`, and none is built with
`proved = False`, `unproved` or `axioms`, or has a module in Rattle's unchecked Rust dialect.

- **Safety and termination.** No undefined behaviour, overflow or out-of-bounds access. Every function ends and
  doesn't panic, except those marked `#[partial]`.
- **Peers' bytes.** The decoders of packets, trace records and replay frames return a `Result` for bits that they
  can't read, and are total: no input makes them panic. The server's `receive_now`, which handles a client's packet, is
  total, so no packet can make the server panic. The client's `receive_now` and `tick` and replay's playback are
  `#[partial]` for the run-time checks listed below, which are about the registry and the host, not the bytes.
  Reading a trace file from disk is `#[partial]` because the file system calls are.
- **Round trips.** Each field of `wire`, `quantize` and `record` says which bits it writes, and reading those bits
  gives the value back, whatever comes after them. For a quantized float, that is the float of its step. The same
  holds of `trace`'s records and headers. For components and cues, the library proves it from each codec's laws, and
  each codec proves its own.
- **An entity's state arrives as it was sent.** `record`'s writers say which slots they choose and every bit that they
  append, for a whole state (as a mask or as a list) and for a delta. Its readers, given those bits, are proved to
  return the same slots, the sender's tags and the sender's words for every component sent, and to leave the bits that
  follow. A component left out of a delta because it hadn't changed is the sender's too. This assumes that each value
  can be sent by its codec (`portable`) and that no bit of `present` is past the archetype's components.
- **Lost packets can't corrupt an entity.** `client_has_what_was_sent` (`server/specs/Lemmas/Exchange.antt`): whatever
  the link loses, repeats, delays or reorders, and whichever packets the client says that it got, a state that the
  client has of an entity in a frame is what the server sent of it in that frame, for the components that the client
  may see. Its steps are what the contracts of the code say:
  - The server writes just the bits of the update, whole or relative to the client's own baseline (`Flush::serialize`),
    and records it (`add_update`). An acknowledgement can only choose a baseline among the updates that were sent. A
    baseline is still what was sent, since the id of a pooled frame names that frame or nothing, for good.
  - The client keeps the state that it reads under the frame of the packet, and what it has of other entities and frames
    stays or is forgotten (`take_whole`, `take_changes`). A delta whose baseline it lacks is refused and changes nothing.

  That the server and the client only ever do these steps, and that an entity is sent at most once in a frame, is by
  their code and not by a theorem about a whole run.
- **What is shown in the registry.** When the client shows a state, the local entity has just that state's tags and
  components, as the codecs restore them. This is so for each entity at the moment when it is shown, if nobody but the
  client wrote its replicated components since the last one; a cue that is played later in the tick may change them.
- **Simulating again.** After a misprediction, each entity starts from the server's state for its own frame, or else
  from what is known of the frame that all go back to. The host's `resimulate` then runs once for each later frame, in
  order, with that frame in the registry, and what is kept as the prediction of a frame is what the registry had. What
  `resimulate` does is the host's to say, with the ghost `Resimulates`.
- **What the display shows** (`update_display`, `client/specs/Display.antt`). The whole display stays as it was if there is
  a buffered entity that can't be shown at all. Otherwise every sample is of an entity that the client knows, and its
  words are those of the states that its `source` names:
  - `Buffered`: the state of the frame before the time to show and, if there is one, that of the very next frame.
    `frame` is the whole part of the time, and `alpha` the single float that is nearest to the rest of it, from 0 to 1.
  - `Predicted`: what was displayed of the last two predicted frames, which is what is predicted for them unless it
    leads there from what was shown before a correction.
  - `Live`: what the registry has.
  - `Previous` and `LatestBuffered` are old on purpose, and only used if nothing is known of the moment.

  A component that both states have, and that is interpolated, is what the codec's `interpolate` makes of the two, of
  which the codec can say more with the ghost `interpolates`. An error that is still fading out is added to it.
- **What the client keeps.**
  - Its names for entities agree: a wire id, a local entity or the id of an entity that outlived its wire id leads
    either nowhere or to the entity that has it, no free index is in use, and there is a replica for each name.
  - A state that the server may still use as a baseline outlasts the frames that come after it.
  - After a buffered entity's state arrives, every frame since the last one is known, as far back as the buffer goes
    (for states of the archetype's size, which a decoded state has).
  - A prediction that is kept, and that the server's state doesn't roll back, had its tags and components. Whether each
    value was near enough is the codec's `should_roll_back`.
  - A rollback goes back at least as far as each mispredicted entity needs, and leaves none on the list.
  - An answer from a server that comes late can't undo a ready connection.
- **Cues.** On the server, a cue is sent with its entity's updates until an update from its frame or later is
  acknowledged, or it expires: neither takes away another cue, and nothing that should go is kept. On the client, a cue
  is only played if its codec's `same` tells it apart from every cue of its frame that the entity is remembered to have
  played. A codec can say more of such cues with the ghost `differ`. Unless it is refused, as there is no entity to play
  it on or its codec's `play` says no, a cue that came is among the played ones afterwards, and confirmed if it came
  from the server. When an update for a buffered entity is taken in, those of its cues whose frames weren't shown yet
  join the ones that wait, in order, and none that waited is lost. Once a frame is shown, exactly the cues of later
  frames still wait, in order. Every other cue that waited, and every cue of an update that doesn't have to wait,
  however late it is, was given to its codec's `play`, in order, unless one that is the same was played before or its
  entity isn't there (`play_due_cues`, `play_decoded_cues`, `play_cues_through`). What a codec's `play` does is the
  codec's to say, with the ghost `Plays`. Whether a frame is shown at all isn't part of this.
- **The client has the server's baseline** (`client_has_the_baseline`, `record/specs/Lemmas/Baselines.antt`). Whatever
  is lost, repeated, late or out of order in either direction, the client has the state that the server's next update of
  an entity is relative to. So it can read that update if it comes before a later one, and no entity is stuck for want
  of a baseline. `rattle/agreement/specs/Lib.antt` states it of the server's `Tracked` and the client's `Received`
  themselves, for any run of the steps that their functions' contracts allow. Only those functions can change that
  state, as its fields are private to them. The server's frame never goes back (`Timeline`): it only goes on by one, or
  to a frame that a caller gives, and `publish_frame` and `skip_to` panic if that is an earlier one. The client can only
  acknowledge a `TakenIn`, which only `Client::take_records` makes, once it has taken in every record of the update.
  Each frame that is published is later than the last one (`Timeline::publish`), and what a flush sends is of the last
  one published. It can't be proved that the link delivers an acknowledgement before its packet's id is used again.
- **A client that comes late doesn't start behind** (`StartsAsJoined` in `client/specs/State.antt`, `Client::start_at`).
  One that the server added is ready and predicts from the very frame that it was told. One that asks has a clock that
  stands still until its first update, and then predicts from that update's frame plus the prediction lead, whatever the
  frame. What the clock estimates of the server's time between frames is in floats, and only tested.
- **No packet is left waiting** (`Server::tick`, `receive_now`, `publish_frame`). `receive_at_tick` adds a packet to the
  end of those that wait, nothing else in a tick adds or drops one, and after a tick that didn't refuse its time none
  waits. A new server has none, and neither `receive_now` nor `publish_frame` leaves one, so a program that uses only
  these can't make `publish_frame` panic for that. That the tick gives each to `receive_now` before it empties the list
  is the loop in `process_queued`, not a theorem.
- **A client is flushed at most once in a frame** (`Replication::begin_flush`, `Flush::run`). An acknowledgement names
  only the frame, so that of one state of an entity would count for another that was sent in the same frame. A flush may
  only begin for a later frame than the client's last one, and nothing else sets which that was, as the field is
  private. `Server::flush` does nothing if it is called again before the next frame is published.
- **An acknowledgement counts for one packet, once** (`SentPackets`). It counts for the last packet that had its id, with
  the frame and the records that were sent in it. Once it was taken, or the server gave the packet up, another
  acknowledgement of that id counts for nothing until a new packet has it.
- **One round trip that comes through is enough** (`one_round_trip_is_enough`, `agreement/specs/Lib.antt`). However much
  was lost before, the next update that the server sends of an entity is later than all that the client has of it, and
  is relative to a state that the client has, so the client can take it in. Once the server hears of that, it has no
  change up to that frame left to send, and its next update is relative to this one. That the codecs can read the update
  back is their own promise.
- **A client catches up** (`a_client_catches_up`, `agreement/specs/Lib.antt`). If an entity stops changing, and one of
  the updates that are sent of it from then on comes through, as does its acknowledgement, then the client has the
  entity's last state and the server stops sending it, however much was lost before and in between. That the link lets
  one through some day isn't part of it, of course.
- **A change is offered until it is heard** (`Tracked::mark_dirty`, `record_sent`, `acknowledge`, `Flush::run`). An
  entity's change stays unsent, however often it is sent, until the client acknowledges a state from its frame or
  later. In particular, a whole flush leaves every change up to its frame unsent, whether it was written, had no room
  or was too big. Each flush offers every such change of the entities in the client's queue, unless the host's last
  priority for the entity isn't above 0, and it stops before it has come to all of them only if the budget ran out
  (`Flush::collect_updates`, `write_updates`). An entity
  with an unsent change is always in the client's queue (`Replication`, its invariant `all_queued`). It isn't part of
  this that the budget is ever enough. An update that is bigger than a packet may be is
  reported and not sent.
- **The queue and the records agree** (`Replication`, its invariants `all_queued` and `recorded`). Every slot in a client's
  queue has a record, and every place that a flush comes to is in the queue, so neither look-up can fail.
- **A number names one entity at a time** (`NetworkIds`, `Destroys::acknowledge`). A client's number for an entity is
  only given to another once it isn't in use, and an acknowledged destroy takes back the destroy of that very name and
  frees its number, and no other. That the client has taken in what it acknowledges is what the point on baselines above
  rests on.
- **The client counts a number's entities as the server does** (`Names::retire_wire`). If the client's version of a number
  is that of the entity that is gone or already the next one, it is the next one after the destroy, whether or not the
  client ever heard of the entity, and however often it is told.
- **Neither side takes an entity for the next one with its number** (`agreement/specs/WireIds.antt`). However updates and
  destroys are lost, repeated, late or out of order, an update that the client takes in is of the entity that has the
  number on the server when it is sent, a destroy never takes away a later entity, and a number and version that both
  sides know mean the same entity. The versions are 32 bits, so this is for a number that is used fewer than 2^32 - 2 times.
- **Pending destroys are told in turn** (`Destroys::order_into`). A flush goes through every destroy that the client hasn't
  acknowledged, once each, those first that were last sent longest ago.
- **An archetype's name fits** (`Schema::archetype_bits`, `write_update_start`). Every archetype that a whole state names
  is one of the schema's, and is written in enough bits to be read back by a side that has as many archetypes.
- **A peer is one client** (`Clients`). No two clients have the same id or the same peer, and at most one plays on the
  server itself, however they come and go.
- **An update packet fits** (`Flush::make_room`, `send_records`). Every update packet that a flush sends is no bigger
  than the MTU and costs no more than the budget has left, and just its cost, with the transport's overhead, is taken
  from that. Senders that share a budget are each lent no more than those before them have
  left of it (`Sharing::run`).
- **An entity that a flush comes to is sent if it fits** (`Flush::write_entity`, `make_room`). Its update is added to the
  records that the flush sends, unless the client may see nothing of it. It is only left out if it alone is bigger than
  a packet may be, or if the budget that is left isn't enough for a packet with it and the records that aren't sent yet.
  When the current packet is full, that is sent first and the update gets a new one. That a host then hands the packet
  on isn't part of it.
- **A flush comes to each entity at most once** (`SendQueue`, `Flush::write_updates`). The queue of a flush can't hold
  the same place of a client's list twice, a place that comes out isn't in it any more, the list has no entity twice,
  and it doesn't change while updates are written. So, with one flush in a frame, no entity
  is in two updates of a frame to the same client.
- **A flush goes by how long entities have waited** (`SendQueue::pop`, `Flush::write_updates`). Of the entities that a
  flush collects, the one that has waited longest is written first, and the earlier one in the client's list if two have
  waited as long. So if the budget runs out, no entity that was left has waited longer than one that the flush came to.
  What is compared is the bits of the entity's `waited`, with a boost if it is marked as referred to
  (`Flush::collect_updates`). `Names::note_reference` sets that mark and `note_sent` clears it, for that entity only.
  That they are called for every reference and every update is tested (`an_entity_that_another_refers_to_is_sent_next`),
  not proved. That these bits are in the order of the floats, as they are positive, isn't proved here: Rattle's library
  has a proof of it, `in_order`, but keeps it to itself.
- **An entity never goes back** (`Client::process_record`). Nothing that a record says takes an entity that the client
  goes on to know to an earlier frame.
- **The server applies what the player did** (`the_server_applies_what_the_player_did`, `agreement/specs/Inputs.antt`).
  Whatever input packets and updates are lost, repeated, late or out of order, the input that the server applies is the
  one that the client recorded for the frame it was meant for. `Inputs::write_packet` writes a packet of recorded
  inputs, `Inputs::read` takes each of them in as it was recorded, and `Inputs::record` never changes one. It is proved
  for inputs that the codec can carry and frames below 2^32 - 1. The packet's acknowledgements, which come first, are
  read back as they were written too (`wire::write_acks`, `read_acks`). Which frame's input is used if the one that is
  due hasn't come isn't part of it.
- **A recorder records what changed** (`Recorder::record`, `Subscribers`). What the server notes for a recorder stays
  noted until the recorder takes it, and taking it gives all of it and starts again with none. A frame that has only
  changes comes after the last recorded one, and within the interval of the last full one. A full frame goes through
  every slot.
- **A recorded frame is what is in its slots** (`Recorder::record`, `write_records`, `write_entity`). If the codec can
  read back the words of every entity, a frame's payload starts with how many records it has, then has one for each slot
  whose entity is gone, and then one for each changed slot that has an entity, in order. That one has the entity's id
  and archetype, a bit for each tag and component that says whether the entity has it, and the words of just the
  components that it has. That is what `ReplayedEntities::apply_state` asks for to give the played entity the same tags,
  and each component as its codec restores it.
- **A recorded frame has every cue** (`Recorder::record`, `note_cues`, `write_cues`, `read_cue_head`). After the records
  comes each cue that the server gave the recorder since the last recorded frame, in order, and then the mark that there
  are no more. Each has the frame, kind, relevance and value that it was emitted with, if its value is one that its
  codec can read back, and names its owner by its slot, or by 0 if it has none. What is before a cue's value reads back
  as it was written.
- **Played entities are playback's own** (`ReplayedEntities`, `show`, `play`). As long as only playback destroys them,
  each entity that stands for a recorded one is alive and is no component of the registry, and none stands for two
  recorded ones. That stays so through every frame, even one that can't be read. When playback has matched its entities
  to a full frame, it has none but those that the frame has the state of (`match_entities`). An entity that playback
  replaces or destroys is no longer alive, unless it is one that the registry refuses to destroy, such as the holder of
  singletons.
- **A state is only its own entity's** (`ReplayedEntities::apply_state`). Reading one entity's state changes none of the
  components that any other entity has, if no component is listed twice and none of the archetype's tags is a component.
- **Playing a frame gives each entity a copy** (`Recorder::record`, `ReplayedEntities::show`, the lemma `plays_back` in
  `replay/specs/Lemmas/Mirrored.antt`). What the recorder promises of a frame's payload is what playback asks for, and
  then the frame is read, and every entity that it has the state of is stood for by one with the same tags and the same
  components, each as its codec restores it, and without those that the entity lacked. This takes the same schema on both
  sides, words that the codecs can read back, no component listed twice or also a tag, a frame after the first, and
  slots below 2^20 - 1.
- **Cues are emitted as they were recorded** (`ReplayedEntities::emit_cues`, the lemma `noted_said` in
  `replay/specs/Lemmas/Said.antt`). If playback reads a frame's cues without an error, the queue that the server sends
  from ends with each of them, once and in order, with the frame, relevance and value that it was recorded with and
  what stands for its owner as the entity. A cue whose owner nothing stands for is left out. Each cue that a
  recorder keeps fits its fields, so playback can read it if its codec can read its value back. That reading the
  entities' states before the cues leaves the queue alone is tested, not proved.
- **A recording stays in order** (`Recording`). Its frames are ever later ones, so what a playback takes is of the
  frames it asked for, and it starts at a full frame that is early enough. If a playback is paused for so long that the
  recording has dropped frames it didn't take, it goes on from the next full frame, and is over if there is none.
- **Other contracts.** For example: an archetype that a schema defines names only the schema's components, at their
  sizes; the clock keeps its lags below its buffers' capacities and its time dilation within its limits, whatever
  times it is given; the link's queue stays in the order of delivery.

Only checked at run time, by panics in `#[partial]` functions:

- **That the registry is the schema's.** A server, a client and a schema are handed a registry on each call. They
  assert that it has the components that the schema was made with.
- **Misuse of the API.** For example: an input when the schema has no input component, a host that asks to predict an
  entity with a component that can't roll back, a priority that is NaN, a time between frames that isn't positive.
- **That the server's tables fit its schema.** The archetype of each slot is one of the schema's, and a frame has as many
  words as its archetype. The slots and frames don't name the schema they are for, so this is checked where they are used.
- **Numbers that don't run out in practice.** For example: 2^32 frames, slots or subscribers.

What the proofs rely on, and what they leave out:

- **The trusted base:** the Rattle compiler's front end, its standard library's foreign calls and the operating
  system. A proved program can still abort when it runs out of stack or heap.
- **Code generation.** The proofs are about the program's semantics, not about the machine code that the backend
  makes of it.
- **Not proved, only tested:** the benchmarks, the differential test drivers, the test crates under `rattle/tests`,
  the components of `sample`, and the C++ trace viewer.
- **Correct contracts:** a proof shows that the code meets its contract, not that the contract is what you wanted.
  Read the contracts that you rely on.

## Wire compatibility with C++

Both ends of a connection have to be Rattle: packets are bit for bit those of the C++ library but for two fields, a bit
that destroys have in addition and the width of an archetype's number. `.ktrace` files have the same format in both. Replay recordings are byte for byte the C++ writer's. The C++ player fails on some recordings, its own
included, because of bugs listed in [`rattle/README.md`](rattle/README.md); the Rattle player reads them all.

`rattle/difftest` checks this. For each seed, a Rattle driver and a C++ driver run the same session over the same lossy
link and print every packet and what each side does, and `run.py` compares what they print. The differences in
behaviour that are deliberate, mostly bugs of the C++ library that the port doesn't have, are listed under
"Differences from C++" in [`rattle/README.md`](rattle/README.md), which also says how to run the checks.

## Architecture

The crates are in [`rattle/`](rattle). Each depends only on the ones it lists, on `decode`, and on Uroko's
`bit_buffer`, `registry` and `storage` where it needs them.

| Crate | What it holds | Depends on |
|---|---|---|
| `decode` | `DecodeError`: why a peer's bytes can't be read | — |
| `quantize` | Numbers in fewer bits: ranged integers and floats, deltas, numbers of two or three widths | `wire` |
| `wire` | The fields of packets: numbers, flags, messages, headers, network ids, frames | — |
| `component` | The `SyncCodec` trait, quantized values as words, an entity's frames, archetypes, entity references, `NetworkOwner` | `wire` |
| `cue` | The `CueCodec` trait, the kinds of cue as nested pairs, and the `CueQueue` that the game emits into | `component`, `wire` |
| `schema` | `Schema`: the components, cues, archetypes and input that both sides agree on | `component`, `cue`, `wire` |
| `record` | What an update says of one entity: that it is gone, or its state, whole or as a delta, and its cues | `component`, `cue`, `wire` |
| `bandwidth` | `Budget`: the bytes that may be sent to a client each tick, and how several senders share them | — |
| `clock` | `ClientClock`: which frames a client shows and predicts, and how fast it runs to stay there | — |
| `trace` | The events of a server or a client, the `.ktrace` format, `DirectoryWriter`, and histories for the viewer | — |
| `server` | `Server`: fixed frames, connections, inputs, what changed, priorities, and the packets for each client | `bandwidth`, `component`, `cue`, `record`, `schema`, `trace`, `wire` |
| `client` | `Client`: updates, the three modes, inputs, prediction and rollback, cues, and the display | `clock`, `component`, `cue`, `record`, `schema`, `trace`, `wire` |
| `agreement` | No code: what holds of a server and a client together, for entities and for inputs | `client`, `component`, `record`, `schema`, `server` |
| `replay` | `Recorder`, `Recording` and `Playback`: a server's frames, kept and played back through another server | `component`, `cue`, `schema`, `server`, `trace`, `wire` |
| `link` | `SimulatedLink`: latency, jitter and loss by a seed, as the C++ link has them | — |
| `sample` | The components of the C++ benchmarks, for `bench` and `difftest`. Unproved. | `component`, `cue`, `schema` |
| `example` | The usage example, the kill cam and the shooter above. Proved. | `client`, `link`, `replay`, `server`, and those below them |
| `bench` | The C++ benchmarks and stress programs, ported. Unproved. | most of the above |
| `difftest` | Seeded drivers of a client, a server and replay, their C++ counterparts, and `run.py` | most of the above |
| `tests` | Tests that drive whole servers and clients, the fuzzer, and stress runs. Unproved. | most of the above |

Some design choices, most of them shared with Uroko:

- **Codecs are nested pairs, not trait objects.** `(a, (b, ()))` keeps each codec's type, and with it its laws. An
  archetype names components by index, and two entries may share a key, which gives one component two encodings.
- **The program is a host.** The server and the client take a `Host` on each call, whose methods send packets, run
  frames, choose modes and get events, instead of keeping callbacks.
- **Values are words.** Quantized values are stored as `u32` words in one buffer for each frame, so frames are compared
  and copied without knowing what is in them.
- **Tracing costs nothing when it is off.** The server and the client are generic over a `Tracer`. With `NoTrace`, the
  default, no tracing code is compiled.

## Tools

The trace viewer is a Dear ImGui program in C++, a CMake project of its own in `tools/trace_viewer`. It reads `.ktrace`
files with its own reader and doesn't link either library. A Rattle server or client writes those files when it is
made by `with_tracer` with a `trace::DirectoryWriter`.

```sh
cmake -S tools/trace_viewer -B build-viewer -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-viewer --target uroko_sync_trace_viewer
./build-viewer/uroko_sync_trace_viewer --trace-dir /path/to/traces
```

`--trace-dir` loads the `.ktrace` files directly inside that directory, and not those of its subdirectories. With
`--control-socket PATH.sock` it takes commands, one per line, for automation: `load path`, `move x y`,
`click x y [left|right|middle]`, `mouse_down x y [button]`, `mouse_up x y [button]`, `scroll x y`,
`screenshot [path]`, `status` and `close`.

## Testing

Proofs cover what the contracts state, and tests check the rest. From `rattle/`, this proves every crate and runs
every test:

```sh
bazel test //...
```

- **Unit tests** in each crate, ported from the C++ tests under the same names. They are proved too.
- **`tests/client`, `tests/server`, `tests/tracing` and `tests/record`:** tests that drive whole servers and clients
  through the public API, with the components and hosts of `tests/fixture`.
- **`tests/fuzz`:** random and damaged packets into a server and a client. Another seed or more iterations look
  further: `bazel test //tests/fuzz:all --test_env=UROKO_SYNC_FUZZ_SEED=7 --test_env=UROKO_SYNC_FUZZ_ITERATIONS=200000`.
- **`tests/stress`:** long runs of a server and clients behind faulty links. More seeds with
  `--test_env=UROKO_SYNC_STRESS_SEED_COUNT=256`.
- **`difftest`:** the differential tests against the C++ library: server packets, client packets, display and cues,
  traced events, trace files and replay files, over as many seeds as you like. `rattle/difftest/cpp/build.sh` builds
  the C++ side from this repository's history; [`rattle/README.md`](rattle/README.md#checking-parity-with-c) has
  the commands.

## Performance

Rattle against the C++ library, both built optimized, on an AMD Ryzen 9 9950X under WSL2. The times are the best of
three runs of each case, in microseconds; below 1 is faster in Rattle. All 128 cases are as
fast or faster in Rattle, with a geometric mean of 0.25; the largest size of each kind is shown here. The bit buffer's
rows are measured on the current Uroko and the others on an earlier one, on which most of the
server's and client's cases took the same time within the noise. `BM_ServerTickInputUpsert` is 17% slower on the current
one, about 1 ns for each new member, and `BM_ClientReceiveDestroySnap` 11%. `BM_ServerTickMutatingAckedDelta` is
one iteration of over a second, most of it page faults, and moved with the machine's state by as much as 2× on both
sides, so its numbers are the medians of runs that alternated with C++'s.

| Case | Rattle µs | C++ µs | Rattle / C++ |
|---|---:|---:|---:|
| `BM_ServerTickPackedFullBudget/65536/8` | 70,632 | 306,922 | 0.23 |
| `BM_ServerTickPackedAckedDeltaShared/65536/8` | 57,776 | 191,611 | 0.30 |
| `BM_ServerTickMutatingAckedDelta/65536/8` | 1,168,374 | 1,211,000 | 0.96 |
| `BM_ServerTickArchetypeDiversity/65536/8` | 168,485 | 713,015 | 0.24 |
| `BM_ServerTickOwnerAudienceMixed/65536/8` | 78,404 | 353,251 | 0.22 |
| `BM_ServerTickDestroyBurst/4096` | 144 | 1,721 | 0.08 |
| `BM_ServerProcessAckPacket/4096` | 75 | 739 | 0.10 |
| `BM_ServerProcessInputPacket/64` | 0.37 | 2.75 | 0.14 |
| `BM_ServerTickInputUpsert/16384` | 112 | 402 | 0.28 |
| `BM_ClientReceiveSnap/4096/16` | 2,972 | 11,683 | 0.25 |
| `BM_ClientReceiveBufferedInterpolation/4096/16` | 2,707 | 12,254 | 0.22 |
| `BM_ClientReceivePredict/4096/16` | 3,861 | 12,368 | 0.31 |
| `BM_ClientTickBufferedAutoInterpolation/4096/16` | 7,884 | 45,707 | 0.17 |
| `BM_ClientPredictTickQuantize/4096/16` | 843 | 3,178 | 0.27 |
| `BM_ClientReceiveSpawnDestroyChurn/4096` | 513 | 2,614 | 0.20 |
| `BM_ClientDrainAckPackets/4096/16` | 27 | 1,076 | 0.03 |
| `BM_ClientSampleFractionalTickSteadyStateOverflow/4096/16` | 142 | 200 | 0.71 |
| `BM_ClientEntityNetworkIdForLocalEntity/16384` | 9.13 | 12 | 0.77 |
| `BM_ClientInputRecordAndDrain/64` | 2.19 | 8.20 | 0.27 |
| `BM_BitBufferUnalignedBytes/16384` | 40 | 166 | 0.24 |
| `BM_BitBufferUnalignedReadUnsigned/16384` | 20 | 41 | 0.50 |
| `BM_BitBufferAppendBits/131072` | 0.09 | 0.11 | 0.75 |

- **Allocations** (`memory_benchmark`): the server makes 15% fewer allocations and allocates 22% fewer bytes; clients
  make 88–94% fewer allocations and allocate 30–45% fewer bytes.
- **Stress programs**, which play a whole game of server and clients: every packet, byte, misprediction and cue is
  the same as in C++. `prediction_stress` (2048 predicted entities, 1800 ticks) takes 2.3 s against 9.4 s, and
  `ball_stress` 0.36 s against 1.36 s, with a peak resident size of 45 MB against 64 MB.

`rattle/bench` has the C++ benchmarks and stress programs, ported case for case, and scripts that run each next to
its C++ counterpart, built by `rattle/difftest/cpp/build.sh` with `RelWithDebInfo`. Run them one at a time on an idle
machine:

```sh
cd rattle
difftest/cpp/build.sh ../build-cpp
bazel build //bench:sync_benchmark
python3 bench/compare.py "$(bazel info execution_root)/$(bazel cquery --output=files //bench:sync_benchmark)" \
    ../build-cpp/build/benchmarks/ashiato_sync_benchmark 3 > compare.txt
```

`bench/compare_memory.py` and `bench/compare_stress.py` do the same for `//bench:memory_benchmark`,
`//bench:prediction_stress` and `//bench:ball_stress`.

## Building

You need x86-64 Linux with AVX2, Bazelisk installed as `bazel`, and a checkout of Rattle at commit
`3237c1496bb7566637d2bacf51c67d8c984d4e56` with its compiler at `rattle/build/rattle`. Bootstrapping that compiler
takes hours. The result is reproducible, and its SHA-256 is
`f33002fbf311d44a0c1d4df229dbcbed5bdb06e401a992fb12f615fdc35747e0`; a community build with that hash is the asset
`rattle-3237c1496-x86_64-linux.tar.zst` of the release `rattle-3237c1496` of `CS21B043/rattle-bench`, whose archive's
SHA-256 is `05c736b843a8db2713e532f3c047bb35ba4d3f7d05e24341dc5c36dc4b74af8d`. Check both hashes before using it.

Rattle isn't in a registry, so name the checkout's `rattle` folder in `rattle/user.bazelrc`, which Git ignores:

```
common --override_module=rattle=/path/to/checkout/rattle
```

If the checkout is under `/tmp`, also add `build --sandbox_add_mount_pair=/path/to/checkout`, since Bazel's sandbox
has its own `/tmp`. Uroko is fetched at a pinned commit. To build against a local checkout of it instead, pass
`--override_module=uroko=/path/to/Uroko/rattle`.

Then prove and test everything from `rattle/`. The first build also proves Rattle's standard library and Uroko, which
takes a while.

```sh
cd rattle
bazel test //...
```

## License

See [LICENSE.md](LICENSE.md).
