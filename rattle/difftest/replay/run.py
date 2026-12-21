"""Has a Rattle and a C++ driver record the same random games and play each other's recordings. Reports any seed where the
files or the prints differ, or where either fails.

    python3 run.py RATTLE_DRIVER CPP_DRIVER [SEEDS] [STEPS] [trace]

`difftest/cpp/build.sh` builds the C++ driver. With `trace`, the events of the payloads that each writes are compared
too, which takes its `replay_traced_cpp`.
"""
import os
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

# C++ throws when a slot has got an entity of another archetype by the time of a full frame. It also misreads references
# if the network ids don't have the default width, which its driver refuses to play.
CPP_CANNOT_PLAY = 3


def run(*command):
    return subprocess.run([str(part) for part in command], capture_output=True, text=True)


def outcome_of(rattle, cpp, seed, steps, folder, traced):
    ours, theirs = folder / f"{seed}.rattle", folder / f"{seed}.cpp"
    printed = []
    for driver, file in ((rattle, ours), (cpp, theirs)):
        recorded = run(driver, "record", seed, steps, file, *(["trace"] if traced else []))
        if recorded.returncode != 0:
            return f"{driver} can't record: {recorded.stderr.strip()}"
        printed.append(recorded.stdout)
    if printed[0] != printed[1]:
        return "traces differ: " + first_difference(printed[0], printed[1])
    if ours.read_bytes() != theirs.read_bytes():
        return "differs: " + first_difference(ours.read_text(), theirs.read_text())
    shown, expected = run(rattle, "play", seed, theirs), run(cpp, "play", seed, ours)
    if shown.returncode != 0:
        return f"rattle can't play: {shown.stderr.strip()}"
    if expected.returncode == CPP_CANNOT_PLAY:
        return f"same file, but C++ can't play it: {expected.stderr.strip()}"
    if expected.returncode != 0:
        return f"c++ can't play: {expected.stderr.strip()}"
    if shown.stdout != expected.stdout:
        if loses_later_references(shown.stdout, expected.stdout):
            return "same file, but C++ loses references to entities that come later in a frame"
        return "differs when played: " + first_difference(shown.stdout, expected.stdout)
    return "same without a session" if "no session" in shown.stdout else "same"


def loses_later_references(rattle, cpp):
    """Whether the prints differ only in references that Rattle finds and C++ doesn't."""
    left, right = rattle.splitlines(), cpp.splitlines()
    if len(left) != len(right):
        return False
    for a, b in zip(left, right):
        if a != b and not (a.endswith(" known") and b == a[: -len(" known")] + " unknown"):
            return False
    return True


def first_difference(left, right):
    left, right = left.splitlines(), right.splitlines()
    for number, (a, b) in enumerate(zip(left, right)):
        if a != b:
            return f"line {number}:\n  rattle: {a[:600]}\n  c++:    {b[:600]}"
    return f"rattle has {len(left)} lines, c++ {len(right)}"


def main():
    rattle, cpp = sys.argv[1], sys.argv[2]
    seeds = int(sys.argv[3]) if len(sys.argv) > 3 else 500
    steps = int(sys.argv[4]) if len(sys.argv) > 4 else 400
    traced = len(sys.argv) > 5 and sys.argv[5] == "trace"
    counts = Counter()
    failed = 0
    with tempfile.TemporaryDirectory() as folder, ThreadPoolExecutor(os.cpu_count()) as pool:
        outcomes = pool.map(lambda seed: outcome_of(rattle, cpp, seed, steps, Path(folder), traced), range(1, seeds + 1))
        for seed, outcome in enumerate(outcomes, start=1):
            if outcome.startswith("same"):
                counts[outcome] += 1
                continue
            failed += 1
            if failed <= 3:
                print(f"seed {seed} {outcome}")
    for outcome, count in counts.items():
        print(f"{count} of {seeds} seeds: {outcome} ({steps} steps each)")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
