"""Runs a C++ stress program and its Rattle port one after the other, each so many times with `--report json` and the
options given, and prints every field of their reports side by side: the least of the times, and the other fields as
the first run gave them, which should be equal.

    python3 compare_stress.py RATTLE_PROGRAM CPP_PROGRAM [RUNS] [-- OPTIONS...]
"""
import json
import subprocess
import sys

# Resident memory is the process's, whose allocator and binary differ, so it is shown but not expected to be equal.
RESIDENT = "memory.rss"


def report(program, options):
    printed = subprocess.run([program, "--report", "json"] + options, capture_output=True, text=True, check=True)
    return json.loads(printed.stdout)


def flattened(fields, prefix=""):
    flat = {}
    for key, value in fields.items():
        if isinstance(value, dict):
            flat.update(flattened(value, f"{prefix}{key}."))
        else:
            flat[prefix + key] = value
    return flat


def is_time(field):
    return field.endswith("_seconds") and field != "ping_interval_seconds"


def best_of(runs):
    best = dict(runs[0])
    for run in runs[1:]:
        for field, value in run.items():
            if is_time(field):
                best[field] = min(best[field], value)
    return best


def main():
    arguments = sys.argv[1:]
    options = arguments[arguments.index("--") + 1:] if "--" in arguments else []
    arguments = arguments[:arguments.index("--")] if "--" in arguments else arguments
    rattle, cpp = arguments[0], arguments[1]
    runs = int(arguments[2]) if len(arguments) > 2 else 3
    ours, theirs = [], []
    for _ in range(runs):
        ours.append(flattened(report(rattle, options)))
        theirs.append(flattened(report(cpp, options)))
    mine, other = best_of(ours), best_of(theirs)
    print(f"{'field':<64} {'rattle':>16} {'c++':>16} {'':>10}")
    for field in sorted(other.keys() | mine.keys()):
        left, right = mine.get(field, "-"), other.get(field, "-")
        if is_time(field) and isinstance(left, float) and right:
            note = f"{left / right:>10.2f}"
        elif field.startswith(RESIDENT):
            note = f"{'measured':>10}"
        else:
            note = f"{'' if left == right else 'DIFFERS':>10}"
        print(f"{field:<64} {left!s:>16} {right!s:>16} {note}")


if __name__ == "__main__":
    main()
