# SPDX-License-Identifier: GPL-2.0-only
"""Audit a Deluxe Gamepad trace offline. Pass the path to trace.log as the only argument.

The host must log NX2_TEST_TRACK_CLOCK and NX2_TEST_GUITAR_EVENTS. A matched
input need not hit a chart note. GemSmasher callbacks indicate hit feedback,
with one callback per lit fret on a chord in the observed TU5 traces.
"""
import argparse
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
import re


# Synthetic controller masks before ReadGamepadSample turns ZL/ZR into axes.
FRETS = (0x0400, 0x0100, 0x0200, 0x0800, 0x1000)
COLORS = ('green', 'red', 'yellow', 'blue', 'orange')
TRACK = re.compile(r'TrackSample (\d+) (\d+) (-?\d+) (-?\d+) ')
DISPLAY = re.compile(r'Display sample (\d+),')
INPUT = re.compile(r'Input after frame (\d+), buttons ([0-9a-fA-F]+) packet (\d+)')
CALLBACK = re.compile(r'Gameplay callback (\w+) (-?\d+) (-?\d+)')


@dataclass
class Press:
    frame: int
    mask: int
    packet: int
    release: int = 0
    overlap: bool = False
    events: list = field(default_factory=list)

    @property
    def slots(self):
        return [i for i, bit in enumerate(FRETS) if self.mask & bit]

    def lanes(self, kind):
        return sorted(slot for _, event, slot in self.events if event == kind)

    def hits(self):
        # A late success unrelated to this swing must not credit the last
        # button packet simply because the player stopped sending inputs.
        swings = {f for f, kind, _ in self.events if kind == 'swing'}
        return sum(kind == 'hit' and f in swings for f, kind, _ in self.events)


def read_trace(lines):
    samples, presses = {}, []
    frame = 0
    current = None
    kinds = set()
    for line in lines:
        if m := TRACK.search(line):
            swap, wall_us, captured, present = map(int, m.groups())
            samples[swap] = wall_us, captured, present
        elif m := DISPLAY.search(line):
            frame = int(m[1])
        elif m := INPUT.search(line):
            frame, mask, packet = int(m[1]), int(m[2], 16), int(m[3])
            if mask:
                overlap = bool(current and not current.release)
                if overlap:
                    current.overlap = True
                current = Press(frame, mask, packet, overlap=overlap)
                presses.append(current)
            elif current:
                current.release = frame
        elif m := CALLBACK.search(line):
            name, a, b = m[1], int(m[2]), int(m[3])
            if name == 'GemPlayer__FretButtonDown':
                kind, slot = 'down', a
            elif name == 'GemPlayer__FretButtonUp':
                kind, slot = 'up', a
            elif name == 'GemPlayer__Swing':
                kind, slot = 'swing', b
            elif name == 'GemTrack__SetFretButtonPressed':
                kind, slot = ('on' if b else 'off'), a
            elif name in ('GemSmasher__Hit', 'GemSmasher__HitBonus'):
                kind, slot = 'hit', a
            else:
                continue
            kinds.add(kind)
            if current and (not current.release or frame <= current.release + 2):
                current.events.append((frame, kind, slot))
    return samples, presses, frame, kinds


def frozen_frames(samples):
    # Both clocks can stay positive during a pause. Brief repeats of a
    # quantized song clock do not by themselves prove a pause.
    frozen = set()
    first = previous = None
    for frame, (wall, captured, present) in samples.items():
        if previous is None or frame != previous + 1 or samples[previous][1:] != (captured, present):
            if first is not None and samples[previous][0] - samples[first][0] >= 250_000:
                frozen.update(range(first, previous + 1))
            first = frame
        previous = frame
    if first is not None and samples[previous][0] - samples[first][0] >= 250_000:
        frozen.update(range(first, previous + 1))
    return frozen


def verdict(press):
    lanes = [press.lanes(k) for k in ('down', 'swing', 'on')]
    if not any(lanes):
        return 'incomplete' if press.events else 'dropped'
    if any(Counter(actual) - Counter(press.slots) for actual in lanes):
        return 'wrong/duplicate'
    if any(actual != press.slots for actual in lanes):
        return 'incomplete'
    if any(press.lanes(k) != press.slots for k in ('up', 'off')):
        return 'release error'
    return 'matched'


def audit(lines):
    samples, presses, last, kinds = read_trace(lines)
    if not samples or not {'down', 'swing', 'on'} <= kinds:
        print('Insufficient evidence. Check TRACK_CLOCK, GUITAR_EVENTS and active song inputs.')
        return 2
    frozen = frozen_frames(samples)
    ignored, totals, masks = Counter(), Counter(), {}
    issues = []
    for press in presses:
        start, stop = press.frame, press.release
        if start not in samples or min(samples[start][1:]) < 0:
            ignored['outside song'] += 1
        elif not press.slots or press.mask & ~sum(FRETS):
            ignored['navigation/mixed'] += 1
        elif press.overlap:
            ignored['overlap'] += 1
        elif not stop or stop >= last:
            ignored['unfinished'] += 1
        elif any(f in frozen or f not in samples or min(samples[f][1:]) < 0
                 for f in range(start, stop + 1)):
            ignored['pause/transition'] += 1
        else:
            status = verdict(press)
            totals[status] += 1
            row = masks.setdefault(press.mask, Counter())
            row['attempts'] += 1
            if status != 'matched':
                detail = ' '.join(f'{k}={press.lanes(k)}' for k in ('down', 'swing', 'on', 'up', 'off'))
                issues.append(f'{status} frame {start} song {samples[start][2]} ms packet {press.packet} '
                              f'mask {press.mask:04x} expected {press.slots} {detail}')
                continue
            row['matched'] += 1
            hits = press.hits()
            row['hit'] += bool(hits)
            row['full'] += hits == len(press.slots)
            row['callbacks'] += hits
            row['slots'] += len(press.slots)
    print(f'Observed {len(presses)} nonzero packets. Excluded {dict(ignored)}')
    print(f'Active packets {sum(totals.values())}. ' + ', '.join(
        f'{key} {totals[key]}' for key in ('matched', 'dropped', 'wrong/duplicate', 'incomplete', 'release error')))
    print('Mask  Fret colors                packets  matched  any hit  full-width hit')
    for mask, row in sorted(masks.items()):
        labels = '+'.join(c for bit, c in zip(FRETS, COLORS) if mask & bit)
        print(f'{mask:04x}  {labels:25} {row["attempts"]:7} {row["matched"]:8} '
              f'{row["hit"]:8} {row["full"]:15}')
    for label, chord in [('Singles', False), ('Chords', True)]:
        group = sum((row for mask, row in masks.items() if (mask not in FRETS) == chord), Counter())
        print(f'{label} delivered {group["matched"]}/{group["attempts"]}, {group["slots"]} fret slots, '
              f'{group["hit"]} with hit feedback, {group["full"]} full-width, '
              f'{group["callbacks"]} smasher callbacks')
    print('Hit feedback counts only same-frame swings. No feedback alone does not indicate a dropped input.')
    for detail in issues[:16]:
        print(detail)
    if len(issues) > 16:
        print(f'{len(issues)-16} additional discrepancies')
    return 1 if issues else (0 if totals else 2)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace', type=Path, help='path to a full guest trace.log')
    trace = parser.parse_args().trace
    if not trace.is_file():
        parser.error('trace file unavailable')
    with trace.open(encoding='utf-8', errors='replace') as f:
        return audit(f)


if __name__ == '__main__':
    raise SystemExit(main())
