#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Measure raw TrackDir movement and submissions in an NX2_TEST_TRACK_CLOCK=1 trace.

TrackSample describes the source picture at swap handling. TrackOutput records
submissions, including intermediate redraws. Neither measures panel refresh.
"""
import argparse
from collections import Counter
from dataclasses import dataclass
from math import ceil, hypot, isclose, isfinite
from pathlib import Path
import re
from statistics import mean, median


@dataclass
class Group:
    index: int
    camera: int
    speed: float
    m31: float
    m11: float
    m33: float
    m13: float


@dataclass
class Sample:
    swap: int
    wall_us: int
    captured: int
    present: int
    proc: int
    boundary: int
    draws: int
    count: int
    invalid: int
    group: Group = None


@dataclass
class Output:
    swap: int
    wall_us: int
    song_us: int
    step: int
    source: Sample = None


RECORD = re.compile(r"Track(Sample|Group|Output)\s+(.+?)(?=Track(?:Sample|Group|Output)\s|$)")


def trace(lines):
    """Collect raw samples and submissions, allowing several messages per line."""
    records, outputs = [], []
    sample = None
    for line in lines:
        for record in RECORD.finditer(line):
            parts = record[2].split()
            if record[1] == "Output":
                try:
                    if len(parts) >= 4:
                        output = Output(*map(int, parts[:4]))
                        if sample is not None and sample.swap == output.swap:
                            output.source = sample
                        if output.step in (0, 1, 2, 3):
                            outputs.append(output)
                except ValueError:
                    pass
                continue
            if record[1] == "Sample":
                sample = None
                try:
                    if len(parts) >= 9:
                        sample = Sample(*map(int, parts[:9]))
                        records.append(sample)
                except ValueError:
                    pass
                continue
            if sample is None or sample.invalid or len(parts) < 10:
                continue
            try:
                index, begin, end = map(int, parts[:3])
                cam, draw_cam = (int(v, 16) for v in parts[3:5])
                data = list(map(float, parts[5:10]))
            except ValueError:
                continue
            if (0 <= index < sample.count <= 16 and 0 <= sample.boundary <= begin < end <= sample.draws
                    and 0 < cam <= 0xffffffff and cam == draw_cam and all(map(isfinite, data))
                    and 0 < data[0] <= 10000 and hypot(data[2], data[4]) > 1e-6
                    and (sample.group is None or index < sample.group.index)):
                sample.group = Group(index, cam, *data)
    return records, outputs


def samples(lines):
    return iter(trace(lines)[0])


def movement(a, b, captured_ms):
    """Return signed scroll time and the full two-axis prediction error in ms."""
    if a is None or b is None or (a.index, a.camera) != (b.index, b.camera):
        return None
    if not all(isclose(x, y, rel_tol=1e-5, abs_tol=1e-6)
               for x, y in ((a.speed, b.speed), (a.m11, b.m11), (a.m13, b.m13))):
        return None
    vx = -a.speed * a.m11 / 1000
    vy = -a.speed * a.m13 / 1000
    dx, dy = b.m31 - a.m31, b.m33 - a.m33
    # Projection recovers effective scroll time. Keep perpendicular errors
    # in the residual so rotations or an incorrect axis cannot pass silently.
    scroll = (dx*vx + dy*vy) / (vx*vx + vy*vy)
    error = hypot(dx - vx*captured_ms, dy - vy*captured_ms) / hypot(vx, vy)
    return scroll, error


@dataclass
class Interval:
    proc: int
    wall: float
    capture: int
    present: int
    motion: tuple = None


def measure(records, start_ms=0, end_ms=None):
    """Only compare adjacent swaps. Isolated clock repeats count as judder."""
    spans, flat = [], []
    excluded = Counter()
    previous = None

    def finish_flat():
        # Pausing usually disables TrackDir entirely. A long plateau with
        # both clocks frozen is also excluded, even at a nonzero song time.
        if sum(i.wall for i in flat) >= 250:
            excluded["flat clocks"] += len(flat)
        else:
            spans.extend(flat)
        flat.clear()

    for current in records:
        prev, previous = previous, current
        if prev is None:
            continue
        wall = (current.wall_us - prev.wall_us) / 1000
        cap = current.captured - prev.captured
        present = current.present - prev.present
        if current.swap != prev.swap+1 or wall <= 0:
            reason = "discontinuity"
        elif min(prev.captured, current.captured, prev.present, current.present) < 0:
            reason = "inactive"
        elif cap < 0 or present < 0 or max(cap, present) > wall+250:
            reason = "seek"
        elif prev.captured < start_ms or (end_ms is not None and current.captured > end_ms):
            reason = "outside window"
        else:
            interval = Interval(current.proc, wall, cap, present, movement(prev.group, current.group, cap))
            if cap == present == 0:
                flat.append(interval)
            else:
                finish_flat()
                spans.append(interval)
            continue
        finish_flat()
        excluded[reason] += 1
    finish_flat()
    return spans, excluded


def distribution(values):
    v = sorted(values)
    return f"median {median(v):.2f}, p95 {v[ceil(0.95*len(v))-1]:.2f}, max {v[-1]:.2f} ms"


def submission_report(outputs, start_ms=0, end_ms=None):
    """Count rates by interval endpoint, excluding gaps between runs."""
    previous = fresh = None
    gaps, errors, raw_errors, fresh_errors = [], [], [], []
    counts, endpoints = Counter(), Counter()
    reversals = breaks = 0
    for current in outputs:
        if current.song_us < start_ms*1000 or (end_ms is not None and current.song_us > end_ms*1000):
            previous = fresh = None
            continue
        extra = current.step != 0
        counts[extra] += 1
        if previous is not None:
            gap = (current.wall_us-previous.wall_us)/1000
            adjacent = (current.swap == previous.swap and current.step == previous.step+1
                        if extra else current.swap == previous.swap+1)
            if not adjacent or not 0 < gap <= 250:
                breaks += 1
                previous = fresh = None
            else:
                delta = (current.song_us-previous.song_us)/1000
                gaps.append(gap)
                errors.append(abs(delta-gap))
                reversals += delta < 0
                endpoints[extra] += 1
        if not extra:
            # Compare both motions over the same fresh-to-fresh wall interval.
            # The original matrix has no intermediate samples.
            if fresh is not None and fresh.source and current.source:
                elapsed = (current.wall_us-fresh.wall_us)/1000
                spans, _ = measure([fresh.source, current.source])
                if elapsed <= 250 and spans and spans[0].motion:
                    raw_errors.append(abs(spans[0].motion[0]-elapsed))
                    fresh_errors.append(abs((current.song_us-fresh.song_us)/1000-elapsed))
            fresh = current
        if fresh is not None:
            previous = current
    if not counts:
        return
    yield (f"Submissions {counts[False]} fresh, {counts[True]} extra, "
           f"intervals {len(gaps)}, breaks {breaks}")
    if not gaps:
        return
    seconds = sum(gaps)/1000
    yield (f"Submission rate {len(gaps)/seconds:.2f}/s "
           f"({endpoints[False]/seconds:.2f}/s fresh, {endpoints[True]/seconds:.2f}/s extra), "
           "gaps " + distribution(gaps))
    yield f"Projected song vs wall, reversals {reversals}, absolute error " + distribution(errors)
    if raw_errors:
        yield f"Matched fresh pairs ({len(raw_errors)}) original matrix vs wall " + distribution(raw_errors)
        yield "Matched fresh pairs projected song vs wall " + distribution(fresh_errors)


def report(records, start_ms=0, end_ms=None):
    records = list(records)
    spans, excluded = measure(records, start_ms, end_ms)
    valid = sum(s.group is not None for s in records)
    yield f"{len(records)} samples, {valid} with usable scrolling groups, {len(spans)} intervals"
    if excluded:
        yield "Excluded " + ", ".join(f"{n} {why}" for why, n in excluded.items())
    if not spans:
        yield "No active intervals"
        return
    yield f"Swap samples {1000/mean(i.wall for i in spans):.2f}/s, gaps " + distribution(i.wall for i in spans)
    for proc, name in ((1, "world"), (2, "post"), (0, "between"), (7, "full")):
        subset = [i for i in spans if i.proc == proc]
        if subset:
            yield f"{name} ({len(subset)}) gaps " + distribution(i.wall for i in subset)
    for field in ("capture", "present"):
        deltas = [getattr(i, field) for i in spans]
        errors = [d-i.wall for d, i in zip(deltas, spans)]
        yield (f"{field} clock repeated {deltas.count(0)} times, mean delta minus wall {mean(errors):+.2f} ms, "
               "absolute error " + distribution(map(abs, errors)))
    stable = [i for i in spans if i.motion is not None]
    if not stable:
        yield "No stable camera pairs"
        return
    # Tolerate the 1 ms quantization of both song stamps and rounded trace floats.
    outliers = sum(i.motion[1] > max(2.0, i.capture*0.10) for i in stable)
    uneven = sum(abs(i.motion[0] - i.wall) > max(2.0, i.wall*0.25) for i in stable)
    yield (f"{len(stable)} stable camera pairs, {outliers} velocity outliers vs captured song (>10% and >2 ms), "
           "matrix residual " + distribution(i.motion[1] for i in stable))
    yield (f"{uneven} velocity outliers vs wall (>25% and >2 ms), "
           "absolute scroll error " + distribution(abs(i.motion[0]-i.wall) for i in stable))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    parser.add_argument("--start-ms", type=int, default=0)
    parser.add_argument("--end-ms", type=int)
    args = parser.parse_args()
    if args.start_ms < 0 or (args.end_ms is not None and args.end_ms <= args.start_ms):
        parser.error("choose a nonnegative start and later end")
    for path in args.logs:
        print(path)
        with path.open(encoding="utf-8-sig", errors="replace") as stream:
            records, outputs = trace(stream)
            for line in report(records, args.start_ms, args.end_ms):
                print("  " + line)
            for line in submission_report(outputs, args.start_ms, args.end_ms):
                print("  " + line)


if __name__ == "__main__":
    main()
