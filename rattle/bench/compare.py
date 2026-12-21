"""Runs the C++ and the Rattle benchmarks one after the other, and prints the best of some runs of each case.

    python3 compare.py RATTLE_BENCHMARK CPP_BENCHMARK [RUNS] [PART_OF_A_NAME...]
"""
import re
import subprocess
import sys


def rattle_times(program, parts):
    printed = subprocess.run([program] + parts, capture_output=True, text=True, check=True).stdout
    return {line.split()[0]: float(line.split()[1]) for line in printed.splitlines()}


def cpp_times(program, parts):
    # "." because Google Benchmark runs everything that a filter matches anywhere.
    command = [program, "--benchmark_filter=" + ("|".join(map(re.escape, parts)) or "."), "--benchmark_min_time=0.2s",
               "--benchmark_format=csv"]
    printed = subprocess.run(command, capture_output=True, text=True, check=True).stdout
    rows = [line.split(",") for line in printed.splitlines() if line.startswith('"BM_')]
    return {row[0].strip('"'): float(row[2]) for row in rows}


def main():
    rattle, cpp = sys.argv[1], sys.argv[2]
    runs = int(sys.argv[3]) if len(sys.argv) > 3 else 3
    parts = sys.argv[4:]
    best = {}
    for _ in range(runs):
        for side, times in ((0, rattle_times(rattle, parts)), (1, cpp_times(cpp, parts))):
            for name, time in times.items():
                pair = best.setdefault(name, [float("inf"), float("inf")])
                pair[side] = min(pair[side], time)
    print(f"{'case':<58} {'rattle us':>12} {'c++ us':>12} {'rattle/c++':>10}")
    for name, (ours, theirs) in best.items():
        if ours != float("inf") and theirs != float("inf"):
            print(f"{name:<58} {ours / 1000:>12.2f} {theirs / 1000:>12.2f} {ours / theirs:>10.2f}")


if __name__ == "__main__":
    main()
