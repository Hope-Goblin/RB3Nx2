# SPDX-License-Identifier: GPL-2.0-only
"""Cross-check fret delivery independently of score and pause events."""
import contextlib
import io
from gamepad_trace import Press, audit, frozen_frames, verdict


def run():
    p=Press(10,0x0300,7,release=14)
    assert verdict(p)=='dropped'
    for lane in (2,1):
        for key in ('down','on','swing','hit','off','up'):
            p.events.append((10 if key not in ('off','up') else 14,key,lane))
    assert verdict(p)=='matched' and p.hits()==2
    p.events.pop()
    assert verdict(p)=='release error'
    p.events.remove((10,'swing',2))
    assert verdict(p)=='incomplete'
    p.events.append((10,'swing',1))
    assert verdict(p)=='wrong/duplicate'
    assert frozen_frames({1:(0,500,510),2:(30000,500,510)})==set()
    assert frozen_frames({1:(0,500,510),2:(250000,500,510)})=={1,2}
    trace=[
        'TrackSample 1 1000 10 20 0 0 12 1 0',
        'Display sample 1, 120000 pixels',
        'Input after frame 1, buttons 0400 packet 20',
        'Gameplay callback GemPlayer__FretButtonDown 0 0',
        'Gameplay callback GemPlayer__Swing 3 0',
        'Gameplay callback GemTrack__SetFretButtonPressed 0 1',
        'TrackSample 2 18000 27 37 0 0 12 1 0',
        'Input after frame 2, buttons 0000 packet 21',
        'Gameplay callback GemPlayer__FretButtonUp 0 0',
        'Gameplay callback GemTrack__SetFretButtonPressed 0 0',
        'Display sample 3, 120000 pixels',
    ]
    with contextlib.redirect_stdout(io.StringIO()):
        assert audit(trace)==0
        assert audit([])==2
        trace[4]='Gameplay callback GemPlayer__Swing 3 2'
        assert audit(trace)==1
    print('PASS gamepad press, swing, chord, release, mismatch, pause and missing data')


if __name__=='__main__':
    run()
