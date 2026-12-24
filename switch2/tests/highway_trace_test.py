#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic host pacing and first-camera mapping checks."""
from math import isclose

from highway_trace import distribution, measure, movement, report, samples, submission_report, trace


def frame(n, song, wall=None, present=None, invalid=0, cam="abc00123", basis="3", speed=100,
          shift=0, draw_cam=None):
    if wall is None:
        wall = 20*n
    if present is None:
        present = song
    # A velocity of (-0.3, 0.4) per ms. Both coordinates must be checked.
    return (f"other log TrackSample {n} {wall*1000} {song} {present} {1+n%2} 4 18 2 {invalid} trailing\n"
            f"TrackGroup 0 4 8 {cam} {draw_cam or cam} {speed} {2-0.3*song+shift:.6f} {basis} "
            f"{1+0.4*song:.6f} -4\n"
            "TrackGroup 1 9 17 000000fa 000000fa 50 10 1 15 0\n")


def parsed(*chunks):
    return list(samples("".join(chunks).splitlines()))


def main():
    data = parsed(*(frame(i, i*20) for i in range(21)))
    spans, excluded = measure(data)
    assert len(spans) == 20 and not excluded
    assert all(isclose(i.motion[0],20) and i.motion[1] < 1e-9 for i in spans)
    summary = "\n".join(report(data))
    assert "50.00/s" in summary and "20 stable camera pairs, 0 velocity outliers" in summary
    assert "world (10)" in summary and "post (10)" in summary
    assert "p95 19.00" in distribution(range(1,21))
    assert len(measure(data, 100, 160)[0]) == 3
    print("PASS stable two-axis scroll, cadence, percentile and window endpoints")

    a, b = parsed(frame(0, 0), frame(1, 20, shift=8))
    scroll, residual = movement(a.group, b.group, 20)
    assert isclose(residual, 16) and scroll < 20
    assert "1 velocity outliers vs captured song" in "\n".join(report([a,b]))
    for change in [dict(cam="00000baa"), dict(basis="2"), dict(speed=101), dict(invalid=1)]:
        changed = parsed(frame(1,20,**change))[0]
        assert movement(a.group, changed.group, 20) is None
    for bad in [dict(draw_cam="12"), dict(basis="nan"), dict(speed=0), dict(cam="0")]:
        assert parsed(frame(0,0,**bad))[0].group.index == 1
    assert parsed(frame(0,0).replace("0 4 8 ", "0 3 8 "))[0].group.index == 1
    assert parsed(frame(0,0).replace("1 9 17 ", "1 9 20 ").replace("0 4 8 ", "0 3 8 "))[0].group is None
    print("PASS velocity outlier, changed camera or basis, malformed draw ranges and fallback group")

    # An isolated repeat followed by a catch-up is real judder, even though
    # the total song and wall time agree and the camera tracks the song.
    repeated = parsed(frame(1,100), frame(2,100), frame(3,140))
    summary = "\n".join(report(repeated))
    assert "capture clock repeated 1 times, mean delta minus wall +0.00 ms" in summary
    assert "0 velocity outliers vs captured song" in summary and "2 velocity outliers vs wall" in summary
    paused = parsed(frame(1,-1), frame(2,100), frame(3,100,200), frame(4,100,330),
                    frame(5,120,350), frame(6,900,370), frame(7,200,390),
                    frame(9,240,430), frame(10,260,430), frame(11,280,450))
    spans, excluded = measure(paused)
    assert len(spans) == 2 and all(i.wall == i.capture == 20 for i in spans)
    assert excluded == {"inactive":1, "flat clocks":2, "seek":2, "discontinuity":2}
    assert not measure(parsed(frame(0,0), frame(1,20,present=900)))[0]
    # Preserve genuine long stalls when the song clock advanced as well.
    assert measure(parsed(frame(0,0),frame(1,350,350)))[0][0].wall == 350
    assert not measure(parsed(frame(0,0), "TrackSample malformed\n", frame(2,40)))[0]
    assert parsed(frame(0,0).replace("trailing\nTrackGroup", "trailing TrackGroup"))[0].group.index == 0
    assert "No active intervals" in list(report([]))
    print("PASS repeats, pauses, seeks, resets, incomplete samples and genuine long gaps")

    raw, outputs = trace("\n".join([
        frame(1, 100, 20), "prefix TrackOutput 1 21000 120000 0 trailing TrackOutput 1 31000 130000 1",
        "TrackOutput 1 41000 140000 2", frame(2, 140, 50), "TrackOutput 2 51000 150000 0",
        frame(3, 150, 70), "TrackOutput 3 71000 170000 0",
    ]).splitlines())
    assert len(raw) == 3 and len(outputs) == 5 and outputs[1].source is raw[0]
    summary = "\n".join(submission_report(outputs))
    assert "3 fresh, 2 extra, intervals 4, breaks 0" in summary
    assert "80.00/s (40.00/s fresh, 40.00/s extra)" in summary
    assert "gaps median 10.00, p95 20.00, max 20.00 ms" in summary
    assert "reversals 0, absolute error median 0.00, p95 0.00" in summary
    assert "Matched fresh pairs (2) original matrix vs wall median 10.00, p95 10.00" in summary
    assert "Matched fresh pairs projected song vs wall median 0.00, p95 0.00" in summary
    assert "2 fresh, 0 extra, intervals 1" in "\n".join(submission_report(outputs, 150, 170))
    print("PASS fresh and intermediate submissions, matched matrix comparison and window")

    # No source samples required. Skip the gap over 250 ms and the missing swap.
    _, outputs = trace(["TrackOutput invalid", "TrackOutput 0 123 456 4",
                        "TrackOutput 1 10000 100000 0", "TrackOutput 1 20000 99000 1",
                        "TrackOutput 2 270000 349000 0", "TrackOutput 3 520001 1000 0",
                        "TrackOutput 5 530001 0 0", "TrackOutput 5 540001 10000 1"])
    summary = "\n".join(submission_report(outputs))
    assert "4 fresh, 2 extra, intervals 3, breaks 2" in summary
    assert "p95 250.00, max 250.00 ms" in summary
    assert "reversals 1, absolute error median 0.00, p95 11.00" in summary
    assert "Matched fresh" not in summary
    _, broken = trace(["TrackOutput 2 0 0 0", "TrackOutput 3 1000 1000 1",
                       "TrackOutput 4 2000 2000 0", "TrackOutput 4 3000 3000 2"])
    assert "intervals 0, breaks 2" in "\n".join(submission_report(broken))
    assert not list(submission_report([]))
    print("PASS reversals, long gaps, missing swaps and orphan redraws")


if __name__ == "__main__":
    main()
