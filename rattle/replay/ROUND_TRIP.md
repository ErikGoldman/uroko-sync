# Replay round trip: what is to be proved

Approved on 2026-12-21. The statements are in AnTT-like notation and get their exact form when they go into
`replay/specs`; the building blocks proved so far are listed below.

## The view

The definitions below type-check in `replay/specs/View.antt`: `Seen`, `View`, `server_view`, `played_view`, `Said`,
`applied`, `after_frame` and `requantized_view`.

Both sides are compared through one abstraction, the *replicated view* of a registry: what a recording can say about it.

```
record Seen where
  archetype : ℕ
  tags : List Bool                      -- by place in the archetype: whether the entity has the tag
  components : List (Option (List ℕ))   -- by place in the archetype: the quantized words, if the entity has it

View = (id : ℕ) → Option Seen           -- by network id, which is one more than the server slot
```

- **Server side.** `server_view codecs ends world slots id` looks up `occupant slots (id - 1)`, which is already in
  `server/specs`. It then takes each component from `Components.words_in codecs ends world index entity`, which is proved
  for `quantize`, and each tag from the registry's `contains`.
- **Player side.** `played_view codecs ends world replayed id` does the same through `ReplayedEntities.entities[id]`
  instead of the slots.

## Theorem R: the recorder writes the view

Let a recorder subscribe to a server whose view at a frame is `V`. When `record` returns a frame, `decode` reads back:

- **Full frame:** exactly the entities of `V`.
- **Delta frame:** a list of records which, applied to the view at the last recorded frame, gives `V`.

```
R : record returns Some frame → ∃ said : Said.
      frame.payload ≡ bits of said
    × after_frame frame.kind (view at the last recorded frame) said ≡ V
    × every component in said fits
```

**What R needs from the server (item 2):** the server's change sets are *complete*. Every slot whose `server_view` entry
changed since the subscriber last took its changes is in `changed` or `destroyed`. This is the same promise a client's
delta relies on, so it is proved once for both.

Progress on completeness. It is a chain of five links:

1. **Proved:** `Watch::count_changes` lists the slot of every entity index that Uroko's registry marks dirty for a
   watched component or tag that the slot's archetype sends. It also lists every slot whose owner is dirty. Counting
   changes only generation counters, never which slot an entity has or a slot's archetype.
2. **Proved:** `Subscribers::note` adds every changed and destroyed slot of a frame to every subscriber's changes,
   and each keeps what it had.
3. **Proved:** `Watch::new` watches every tag and component of every archetype in the schema, so a change of it
   counts in that archetype.
4. **Proved:** `Arrivals::collect` puts every entity whose `Replicated` was removed in `gone`, and every live
   entity whose `Replicated` is dirty (or every one, when asked for all) in `marked`, with its value. `Slots` keeps
   an invariant (`specs.Indexed`): each index points at an active slot of an entity with that index, each active slot
   is pointed at by its entity's index, and the free slots are inactive and listed once. `stop_replicating` leaves
   the index without a slot, so `add` is only called for an index that has none. `take_arrivals` ensures
   `specs.Announced`: every entity replicated when it began is still replicated in the same slot, or its slot and
   entity are in `destroyed`. `collect` also ensures that the marked entities' indices are distinct, and
   `take_arrivals` ensures `specs.ArrivedUpTo`: each marked entity whose archetype is in the schema ends replicated as
   itself, in a slot that is in `changed`; and `specs.Released`: each index in `gone` that isn't marked again ends
   without a replica.
   Together, in `Server::note_changes`, which `publish_changes` runs first:
   - `departures`: every entity replicated before the frame still is, in the same slot, or every subscriber has its
     slot among the destroyed.
   - `arrivals`: every marked entity whose archetype is known is replicated as itself, and every subscriber has its
     slot among the changed.
   - `dirty`: for each watched component, every dirty member whose slot sends it is among every subscriber's changed.
5. **Open, Uroko:** a value whose `value_of` or `contains` differs from what it was at the last `clear_all_dirty` is
   dirty, or has a removal. Uroko records dirty marks per write, but doesn't state this across operations yet. It needs
   a ghost snapshot at each clear, and belongs in Uroko's registry.
   A second, smaller Uroko fact would remove a runtime check here: each member of a component is a live entity whose
   slot in `entity_slots` has that index. `world::entity_at` asserts it today, because the registry's contracts don't
   say it.

## Building blocks that both theorems use

- **Proved: records.** `write_destroyed`/`write_state` append `record_bits`, and `read_record` reads them back.
- **Proved: components.** `write_component` appends the head and then the value's bits. `read_component` reads such
  bits back: the same index, the same length, and exactly the value's bits added to its buffer, with what follows left
  unread. The player reads components only through it. Its proof needs the cursor to be within the bits after a
  successful read, which `wire::read_number`, `read_count` and `read_component_head` now promise.
- **Proved: one component, recorded.** `Recorder::write_component_of`: if the entity's words for the component are
  `words`, and they are `portable`, it appends the place, the length of their encoding, and their encoding: exactly the
  bits that `apply_component` reads.
  It also promises the entity has words for the component: it asserts what `quantize` returns. The patched Uroko now
  says why that holds: `Registry::get` ensures `present`, that it finds a value exactly when the registry `contains`
  the entity (proved in `Component::get` from its `paired` ghost), and `Components::quantize` passes it on as
  `present`. What is left to drop the assert: a contract for `present_components`, that bit `i` is set exactly when
  the registry contains component `i`, so that `write_component_of` can require `contains` instead.
- **Proved: writing one entity leaves the others.** `Components::apply` and `remove` ensure `other_entities`: an entity
  with another index keeps its words (proved automatically from Uroko's `with_value`/`without_value`). Uroko's
  `add_tag` and `remove_by_id` ensure `others_kept` (in the patch), and `set_tag` passes it on as `other_entities`.
  The patched Uroko's `destroy` ensures `others_kept`: every component other than the entity's own keeps what it holds
  (`specs.item_in`) for every other index. `Component::remove_untyped` proves it of one row from its `paired` ghost,
  and `destroy` carries it through its loop over the components. Still to do here: a lemma that turns `item_in` into
  `words_in`, and the frame level that uses it.
- **Proved: one entity's state, played.** `apply_state` ensures `reads_back`: given the state's archetype, a live
  replayed entity for its id, and entries that are readable, apart, and exactly the components whose bit in `present`
  is set (`specs.CoversPresent`), it returns `Ok` with the input just past the entries; each tag of the archetype is
  set as its bit in `tags` says; and each component has the requantized words of its entry (`specs.words_at`), or
  none if it has no entry. This is Theorem P for one entity; what is left of P is the frame: `match_entities`
  (creating, destroying and reusing entities), and the two passes over the records.
- **Proved: an entity's tags, set together.** `apply_tags` ensures `sets` (each tag of the archetype ends as its bit
  in the state says, for a live entity), `others` (no storage but the archetype's tags changes) and `entities`.
- **Proved: component writes leave the rest alone.** `apply_component`, `apply_components` and `remove_absent` ensure
  `storage` and `entities`, together `specs.KeptOutside`: only the archetype's components' storage changes. With the
  archetype's `tags_not_components`, that keeps the tags that `apply_tags` set.
- **Proved: setting a tag sets it, and touches only that tag.** `set_tag` promises `others`, `entities`, and `sets`:
  a live entity ends with the tag exactly when `on`. That uses two clauses that `patches/uroko-registry-distinct.patch`
  adds to Uroko: `add_tag` ensures `tagged`, and `remove_by_id` ensures `gone`. The same patch adds the registry
  invariant `distinct` (no component has an entity twice), which the recorder's fact will build on.
- **Proved: components touch only their own storage.** `Components::apply` and `remove` now promise `others` (every
  other component's storage is as it was) and `entities` (which entities are alive is as it was). A new obligation,
  `words_in_local`, says what an entity has of a component reads only that component's storage and which entities are
  alive (`specs.ReadsOwn`). Both impls meet it; the tuple's goes through `specs.pair_local`. Together they let the
  player's entity loop keep what earlier components were given.
- **Proved: an archetype's components keep their values apart.** `Archetype` has a ghost invariant `apart`
  (`specs.Apart`): no two of its components have ids with the same index, so no two share storage. `add_component`
  rejects a duplicate by its index, where it compared whole entities before; live component keys never share an
  index, so the same archetypes are accepted.
- **Proved: an archetype's tags keep their values apart too.** Two more ghost invariants of `Archetype`: `tags_apart`
  (no two tags share an index) and `tags_not_components` (no tag shares an index with a component). `add_tag` compares
  indices, and `add_component` rejects a component whose index is a tag's. These checks run only when an archetype is
  defined.
- **Proved: each archetype's components are the schema's.** `Schema` has a ghost invariant `of_components`: every
  archetype's components have the ids that its `components` give them (`specs.AreOf`), and `Schema::archetype` says so
  of what it returns (`are_of`). With `apart`, two components at different places of an archetype are in different
  storage, so applying one keeps what the other was given.
- **Proved: one component, played.** `ReplayedEntities::apply_component`: if the next bits are a component as
  `write_component` wrote it, and its words are `portable`, it reads exactly those bits, returns `Ok`, and the entity
  ends with `requantized` of the words. This takes option 3 below (an explicit `portable` assumption) and asserts that
  `apply` succeeds.
- **Proved: an entity's components, played.** `ReplayedEntities::apply_components`: given a list of entries (place,
  component, words) whose bits (`specs.entries_bits`) come next, each at its place in the archetype, `portable`, small
  enough, and no two at one place, it reads exactly those bits and the entity ends with every entry's requantized words
  (`specs.AppliedUpTo`). `apply_component` now also promises that the archetype's other components keep their words.
- **Proved: absent components, played.** `remove_absent`: every component of the archetype whose bit in `present` is
  clear ends without words, and every one whose bit is set keeps what it had. Still to connect: the entries to the
  `Seen` view and to `present`, and tags.

## Theorem P: the player rebuilds what it reads

Let the player have view `P` and read frame `f`, and let `show` return `Ok`. Then:

```
P : f.payload ≡ bits of said → show returns Ok →
    played_view after ≡ requantized_view (after_frame f.kind P said)
```

- **Requantizing.** `requantized` passes each component's words through `Components.requantized`, which is proved for
  `apply`.
- **On error.** If `show` returns `Err`, nothing is promised. Its doc already says some entities may have changed. This
  could be strengthened later, as part of item 3.

## Corollary: playing a recording rebuilds the server

Show every recorded frame in order, from the first full frame. After each one, the playback's view equals the server's
view at that frame:

```
played_view ≡ server_view    at every recorded frame
```

The proof goes:

1. Combine R and P.
2. Remove `requantized`. By `rounds_once`, requantizing words that satisfy `Fits` changes nothing.

`Fits` can't be proved of *every* value as a ghost fact, because a ghost function doesn't know a `u8` field is below 256.
It comes from each `quantize` call's `ensures fits`. So R also says that every component the frame says was written by
`quantize`, and so fits. That fact travels with the frame into the corollary.

## Open points

1. **References.** A component that holds an `EntityReference` stores a network id. Both sides use the same ids, so
   equality holds word for word. That still needs saying, because playback resolves ids to *its own* entities. Plan:
   state the view in network ids, which is the form above, and prove separately that `entity(id)` maps those ids to the
   playback's entities one-to-one.
   Finding: `serialize` and `deserialize` round-trip only `portable` values, and `quantize` promises `Fits`, not
   `portable`. In every codec here `portable` is the same range check as `Fits`, except references, whose `portable` is
   false by design. Proposed: a codec obligation `fits_portable` (`Fits codec value → portable codec value ≡ true`) for
   codecs without references; R and P are then stated for reference-free components, and references get their own
   theorem.
   Tried: a plain trait obligation is enforced on every `SyncCodec` impl, reference codecs included, which can't meet
   it. It needs the obligation tied to `HAS_REFERENCES = false`, or a separate trait for reference-free codecs.
2. **Cues** are left out of the view. Whether a played frame emits the recorded cues is a separate, smaller theorem.
3. **Frame order.** `Recording::push` restarts on a frame that isn't later than the last. The corollary is stated per
   run of increasing frames.
4. **Applying to a dead entity.** `apply` promises that it stored the words only when it returns true. The player now
   asserts that it does: a replayed entity is alive while its frame is read.
5. **Panics.** `record` panics on a frame with more than 65535 records, or a component longer than 65535 bits. The
   theorems hold for the runs that don't panic.
