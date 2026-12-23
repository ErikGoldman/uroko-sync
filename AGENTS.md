# Working in this repository

Uroko Sync is a library for fixed-tick, predictive networking for online games: a server and several clients,
entities replicated with settings, and clients that follow each entity in snap, buffered interpolation or predict mode.
The library is the Rattle crates in `rattle/`, on the Uroko ECS; the repository's `README.md` says how to build them and
what is proved, and `rattle/README.md` how they differ from the C++ library they port and how parity is checked.
`tools/trace_viewer` is the C++ Dear ImGui trace viewer, a CMake project of its own.

Implement sync code, tests and benchmarks here. If a measured limitation of the ECS needs a change to Uroko, suggest
the change to its internals or API rather than working around it; `rattle/README.md` lists those suggested so far.

This is under active development with no users, so never prioritize backwards compatibility.

## Gotchas

Entity ids are not the same on the server and on each client. To send a reference to another entity, store an
`EntityReference` and write it with `write_reference`.

## Proofs and tests

- `cd rattle && bazel test //...` proves every crate and runs every test. A change is done only when that passes.
- Every library crate is `#![total]` and proved. Never use `proved = False`, `unproved` or `axioms` in one; only
  benchmarks, test crates and difftest drivers are unproved. Decoding a peer's bytes returns a `Result` and must never
  panic; a panic is only for misuse of the API.
- Answer unproved goals in a crate's `proofs/`, and loop invariants in its `proofs/Invariants.antt`. Reshape code into
  small functions with named clauses before writing hand proofs.
- To check that a contract has teeth, plant a bug in a copy of the tree, built with its own `--output_base`, and
  confirm the build refuses it.
- Never run two Bazel builds against the same output base at once. Several output bases sharing the workspace rewrite
  its `bazel-bin` link, so take binaries from `$(bazel info execution_root)/$(bazel cquery --output=files //TARGET)`.

## Parity with the C++ reference

The C++ library is at commit `5bddfeb` of this repository's history. `rattle/difftest/cpp/build.sh OUT` builds its
difftest drivers and benchmarks from there, the client's with `fixes.patch`. After changing what is sent, traced or
recorded, run the server, client, traced and replay difftests as `rattle/README.md` says. Packets, trace files and
replay files must stay bit for bit those of C++; a deliberate difference goes in "Differences from C++" in
`rattle/README.md`, with its reason.

## Performance

This is a high-performance library. Consider the effect of any change on every operation, and suggest benchmark cases
for any significant change. Keep the hot paths (tick, flush, process, receive, prediction, display) free of
allocation churn and extra passes.

- Build benchmarks with `cd rattle && bazel build //bench:sync_benchmark` (and `memory_benchmark`,
  `prediction_stress`, `ball_stress`, `sharing_stress`), which are optimized whole programs.
- Run cases serially, on an idle machine, never overlapping long jobs. Prefer focused cases (the benchmark takes parts
  of names) for confirmation runs. Record the command and binary path in any summary.
- Compare with C++ through `rattle/bench/compare.py`, `compare_memory.py` and `compare_stress.py`.
- `OPTIMIZATION_EXPERIMENTS.md` and `BANDWIDTH_EXPERIMENTS.md` record experiments on the C++ library before the port,
  whose ideas the Rattle crates keep. Add new experiments to them.

## Fuzzing

Update and rerun the protocol fuzzer (`rattle/tests/fuzz`, with `UROKO_SYNC_FUZZ_ITERATIONS` and
`UROKO_SYNC_FUZZ_SEED`) whenever message ids, packet fields, component or cue serialization, or receive-side validation
change.

## Trace viewer

Build it with `cmake -S tools/trace_viewer -B build-viewer`. To check a UI change, run it with
`--control-socket PATH.sock` for remote automation. Commands are one per line: `move x y`, `mouse_down x y`,
`scroll x y`, `screenshot PATH`. Sleep briefly between inputs so the UI can refresh, and use the screenshots. The
viewer compiles with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Werror`.
