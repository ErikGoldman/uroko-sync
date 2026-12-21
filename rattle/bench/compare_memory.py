"""Runs the C++ and the Rattle memory benchmarks, and prints their counters side by side. The counts are the same from
run to run, so each runs once.

    python3 compare_memory.py RATTLE_MEMORY_BENCHMARK CPP_MEMORY_BENCHMARK
"""
import json
import subprocess
import sys

COUNTERS = ("allocation_calls", "allocated_bytes", "peak_live_allocations", "peak_live_bytes", "retained_allocations",
            "retained_bytes")


def rattle_counts(program):
    printed = subprocess.run([program], capture_output=True, text=True, check=True).stdout
    cases = {}
    for line in printed.splitlines():
        name, *fields = line.split()
        cases[name] = {key: float(value) for key, value in (field.split("=") for field in fields)}
    return cases


def cpp_counts(program):
    printed = subprocess.run([program, "--benchmark_format=json"], capture_output=True, text=True, check=True).stdout
    return {case["name"].removesuffix("/iterations:1"): case for case in json.loads(printed)["benchmarks"]}


def main():
    ours, theirs = rattle_counts(sys.argv[1]), cpp_counts(sys.argv[2])
    print(f"{'case':<44} {'counter':<22} {'rattle':>12} {'c++':>12} {'rattle/c++':>10}")
    for name, counts in ours.items():
        if name not in theirs:
            continue
        for counter in COUNTERS:
            mine, other = counts[counter], theirs[name][counter]
            ratio = f"{mine / other:>10.3f}" if other else f"{'-':>10}"
            print(f"{name:<44} {counter:<22} {mine:>12.0f} {other:>12.0f} {ratio}")


if __name__ == "__main__":
    main()
