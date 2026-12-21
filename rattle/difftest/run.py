"""Runs a Rattle and a C++ driver on the same seeds and reports any seed where what they print differs, or where either
fails.

    python3 run.py RATTLE_DRIVER CPP_DRIVER [SEEDS] [STEPS] [trace]

Packets to different receivers may be printed in any order between two other lines, and so may traced events. With
`trace` the drivers print those too, if they can. The parts that differ on purpose aren't compared.
"""
import os
import re
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

PACKET = re.compile(r"  to (\d+): ")
TRACED = "  trace "

FRACTION = re.compile(r"(?<==)-?\d+\.\d+(e[+-]?\d+)?|(?<==)-?\d+e[+-]?\d+")
SINGLE = re.compile(r"(?<=_measured=)[^,]+|(?<=_dilation=)[^,]+")
UNCOMPARED = [
    # These name entities by their place in a registry, and failures by where in the code they are.
    re.compile(r"(?<=server_entities=\[)[\d,]*"),
    re.compile(r"(?<=\{entity=)\d{10,11}(?=,)"),
    re.compile(r"(?<=apply_failure=)\w+"),
    # C++ has it from before the update that it reports about.
    re.compile(r"(?<=,buffered_frame=)\d+"),
    # Rattle doesn't look into what a codec wrote.
    re.compile(r" (Boom|inputs|input_frame|input_count)@\d+\+\d+"),
    re.compile(r"(?<=archetype=)-?\d+(?=.*payload_kind=cue)"),
    # C++ gives the frame of the state before.
    re.compile(r"(?<= TagApplied client=1 frame=)\d+"),
    # Rattle knows it even when the client has no name for the entity yet.
    re.compile(r"(?<= wire=0 version=0 archetype=)-?\d+"),
]
# C++ logs only some of the updates that it can't read, and the scratch copy that behaves like Rattle removes components
# that aren't there.
UNMATCHED = re.compile(r"apply_failure=(Malformed|\w+_(read|deserialize)_failed|\w+_invalid)\b| Client ComponentRemoved ")
# When the link repeats an update that the client refuses, C++ sometimes logs only one copy.
REFUSED = "applied=false"
# C++ leaves the mode out for the other kinds.
HAS_MODE = re.compile(r" (ModeChanged|FrameComponent|ResimulatedFrameComponent|ComponentReceived) ")
MODE = re.compile(r"\w+>\w+(?= remove=)")
# What C++ reports as the state after inputs were filled in is from before that.
FILLED = re.compile(r"stage=(pong_)?prefill_applied")
OUTDATED = re.compile(r"(?<=last_recorded_input=)\d+|(?<=measured_prediction=)\d+")


def printed(driver, seed, steps, options):
    run = subprocess.run([driver, str(seed), str(steps), *options], capture_output=True, text=True)
    if run.returncode != 0:
        return None, run.stderr.strip()
    return by_receiver(run.stdout.splitlines()), None


def by_receiver(lines):
    ordered, packets, events = [], [], []
    for line in lines + [""]:
        if line.startswith(TRACED):
            if not UNMATCHED.search(line):
                events.append(comparable(line))
            continue
        ordered += sorted(once_if_refused(events))
        events = []
        packet = PACKET.match(line)
        if packet:
            packets.append((int(packet.group(1)), line))
            continue
        ordered += [line for _, line in sorted(packets, key=lambda packet: packet[0])]
        packets = []
        ordered.append(line)
    return ordered


def once_if_refused(events):
    refused = {event for event in events if REFUSED in event}
    return [event for event in events if REFUSED not in event] + list(refused)


def comparable(event):
    # Rattle prints these with the digits that tell them from other f32s, which are fewer than they have.
    event = SINGLE.sub(lambda number: repr(struct.unpack("f", struct.pack("f", float(number[0])))[0]), event)
    event = FRACTION.sub(lambda number: f"{float(number[0]):.6g}", event)
    if not HAS_MODE.search(event):
        event = MODE.sub("", event)
    if FILLED.search(event):
        event = OUTDATED.sub("", event)
    for part in UNCOMPARED:
        event = part.sub("", event)
    return event


def first_difference(left, right):
    for number, (a, b) in enumerate(zip(left, right)):
        if a != b:
            return f"line {number}:\n  rattle: {a}\n  c++:    {b}"
    return "the outputs have different numbers of lines"


def main():
    rattle, cpp = sys.argv[1], sys.argv[2]
    seeds = int(sys.argv[3]) if len(sys.argv) > 3 else 500
    steps = int(sys.argv[4]) if len(sys.argv) > 4 else 400

    options = sys.argv[5:]

    def problem_of(seed):
        (ours, our_error), (theirs, their_error) = (
            printed(driver, seed, steps, options) for driver in (rattle, cpp)
        )
        if our_error or their_error:
            return f"rattle failed: {our_error}; c++ failed: {their_error}"
        return None if ours == theirs else first_difference(ours, theirs)

    differing = 0
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for seed, problem in enumerate(pool.map(problem_of, range(1, seeds + 1)), start=1):
            if problem is None:
                continue
            differing += 1
            if differing <= 3:
                print(f"seed {seed} differs: {problem}")
    print(f"{seeds - differing} of {seeds} seeds the same ({steps} steps each)")
    sys.exit(1 if differing else 0)


if __name__ == "__main__":
    main()
