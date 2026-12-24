#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare full-host or console menu logs without copying any game content."""
import argparse
from pathlib import Path
import re
from statistics import median

HEADER = re.compile(r"^(?:(?:(?:slopband3|Bandswitch) )?NX2|RB3Nx2) [0-9]+\.", re.M)
GAME = ("slopband3 ", "Bandswitch ", "RB3Nx2 ")
SAMPLE = re.compile(r"last 60 swaps (\d+(?:\.\d+)?) FPS, (\d+) rasterized, mean raster (\d+) us")
ROUTE = ("splash_screen", "first_time_calibration", "main_hub_screen", "dx_welcome_screen",
         "song_select_enter_screen", "song_select_screen", "main_hub_screen")
GAME_CLOCK = re.compile(r"song clock (-?\d+) ms at (\d+) ms, audio (\d+) blocks, (\d+) drains")
STAGE = re.compile(r"venue frames (\d+), live stage overlays (\d+)")
TRACK = re.compile(r"fresh gap p95 (\d+) us, worst (\d+) us, track hits (\d+), track misses (\d+), "
                   r"parallel track (\d+), recovered panels (\d+), particle draws (\d+), "
                   r"quads (\d+), rejected (\d+)")


def track_windows(text, start_ms=0, end_ms=None):
    """Return complete advancing batches. Counter deltas cover the same window as the latest gap."""
    previous = None
    for line in text.splitlines():
        if line.startswith("Entering ") or HEADER.match(line):
            previous = None
        clock = GAME_CLOCK.search(line)
        if not clock:
            continue
        record = TRACK.search(line)
        if not record:
            previous = None
            continue
        p95, worst, *totals = map(int, record.groups())
        song, wall = int(clock[1]), int(clock[2])
        if (previous and previous[0] >= start_ms and (end_ms is None or song <= end_ms)
                and 0 < song-previous[0] <= 2*(wall-previous[1])):
            delta = tuple(a-b for a, b in zip(totals, previous[2]))
            if min(delta) >= 0 and 0 < p95 <= worst:
                yield p95, worst, *delta
        previous = song, wall, totals


def stage_rates(text, start_ms=0, end_ms=None):
    """Count completed backgrounds and drawn track panels over advancing game time."""
    prev = None
    for line in text.splitlines():
        if line.startswith("Entering ") or HEADER.match(line):
            prev = None
        clock, stage = GAME_CLOCK.search(line), STAGE.search(line)
        if not (clock and stage):
            continue
        sample = tuple(map(int, clock.groups() + stage.groups()))
        if prev and prev[0] >= start_ms and (end_ms is None or sample[0] <= end_ms):
            song, wall, blocks, drains, venues, panels = (a-b for a, b in zip(sample, prev))
            if 0 < song <= 2*wall and min(blocks, drains, venues, panels) >= 0:
                yield song, wall, drains, venues, panels
        prev = sample


HIGHWAY = re.compile(r"highway fresh (\d+), redraws (\d+), highway submit p95 (\d+) us, "
                     r"longest (\d+) us, redraw wait max (\d+) us, redraw backoffs (\d+)"
                     r"(?:, late redraws (\d+), slow redraws (\d+)(?:, busy redraws (\d+))?)?")
LIGHTING = re.compile(r"lit passes (\d+), points (\d+), boxes (\d+), AO (\d+), "
                      r"shadow requests (\d+), UV transforms (\d+), shader matches (\d+)/(\d+), "
                      r"lighting fallbacks (\d+)")
GPU_LIGHTING = re.compile(r", lit draws (\d+), filtered draws (\d+)(?:, contact passes (\d+))?$")


def _timed_pairs(text, pattern, start_ms, end_ms):
    """Pair adjacent clock samples, never bridging a missing batch or an audio reset."""
    prev = None
    for line in text.splitlines():
        if line.startswith("Entering ") or HEADER.match(line):
            prev = None
        clock = GAME_CLOCK.search(line)
        if not clock:
            if line.startswith("Scene "):
                prev = None
            continue
        data = pattern.search(line)
        if not data:
            prev = None
            continue
        song, wall, blocks, drains = map(int, clock.groups())
        fields = tuple(int(x) for x in data.groups() if x is not None)
        if prev and prev[0] >= start_ms and (end_ms is None or song <= end_ms):
            ms = wall-prev[1]
            if 0 < song-prev[0] <= 2*ms and blocks >= prev[2] and drains >= prev[3]:
                yield ms, prev[4], fields
        prev = song, wall, blocks, drains, fields


def highway_windows(text, start_ms=0, end_ms=None, *, include_worker=False):
    """Keep fresh frames separate from extra submissions. Older builds omit worker counts."""
    for ms, prev, now in _timed_pairs(text, HIGHWAY, start_ms, end_ms):
        fresh, extra, p95, longest, wait, backoffs = now[:6]
        frames, added, holds = fresh-prev[0], extra-prev[1], backoffs-prev[5]
        # Late slots were skipped. Slow redraws were submitted and are
        # already included in added. Neither count is a per-window maximum.
        worker = tuple(a-b for a, b in zip(now[6:], prev[6:]))
        if frames > 0 and min(added, holds, *worker) >= 0 and 0 < p95 <= longest:
            sample = ms, frames, added, p95, longest, wait, holds
            yield (*sample, worker) if include_worker else sample


def worker_summary(worker):
    complete = [row for row in worker if row]
    if not complete:
        return None
    late, slow = (sum(row[i] for row in complete) for i in range(2))
    busy = [row[2] for row in complete if len(row) == 3]
    detail = f", {sum(busy)} busy redraw attempts" if busy else ""
    if busy and len(busy) != len(complete):
        detail += f" (reported in {len(busy)}/{len(complete)} intervals)"
    return (f"Highway worker over {len(complete)} advancing intervals, "
            f"{late} late slots skipped, {slow} slow submissions{detail}")


def lighting_windows(text, start_ms=0, end_ms=None):
    """Subtract cumulative scene counters to exclude menu work and paused frames."""
    for _, prev, now in _timed_pairs(text, LIGHTING, start_ms, end_ms):
        delta = tuple(a-b for a, b in zip(now, prev))
        if min(delta) >= 0 and delta[6] <= delta[7]:
            yield delta


def lighting_summary(counters):
    lit, points, boxes, ao, shadows, uv, matched, sampled, rejected = counters
    ratio = f" ({100*matched/sampled:.1f}%)" if sampled else ""
    return (f"{matched}/{sampled} shader matches{ratio}, {lit} lit passes, {points} with point lights, "
            f"{boxes} with box lighting, {ao} with AO, {shadows} shadow requests, "
            f"{uv} UV transforms, {rejected} lighting fallbacks")


def stage_work(text):
    """Report cumulatives separately from the advancing-song rates."""
    fields = (
        (r"promoted worlds (\d+), extra worlds (\d+), venue backoffs (\d+)",
         "Venue scheduling by last sample, {} promoted, {} additional, {} backoffs"),
        (r"partial venue trials (\d+)", "Three-quarter venue trials by last sample, {}"),
        (r"device binds saved (\d+), device states saved (\d+), instance uploads saved (\d+)",
         "Device work avoided by last sample, {} binds, {} state groups, {} instance uploads"),
        (r"codebook entries native (\d+), vectors native (\d+), book checks (\d+), book fallback (\d+)",
         "Native audio by last sample, {} entries, {} vectors, {} checks, {} fallbacks"),
        (r"menu backgrounds (\d+), menu world panels (\d+), menu world ticks (\d+), menu HUD draws (\d+)",
         "Menus by last sample, {} backgrounds queued, {} extra panels on {} world ticks, {} UI draws"),
        (r"Menu chunk reads native (\d+), checked (\d+)", "Menu stream reads, {} accelerated, {} verified"),
        (r"menu HUD draws \d+, partial scenes (\d+)", "Menu backgrounds with unsupported draws, {}"),
    )
    for pattern, label in fields:
        matches = re.findall(pattern, text)
        if matches:
            values = matches[-1]
            yield label.format(*values) if isinstance(values, tuple) else label.format(values)
    lighting = LIGHTING.findall(text)
    if lighting:
        yield "Scene lighting by last sample, including menus, " + lighting_summary(map(int, lighting[-1]))
    highway = HIGHWAY.findall(text)
    if highway:
        backoffs, late, slow, busy = highway[-1][5:]
        detail = f", {late} late slots skipped, {slow} slow submissions" if late and slow else ""
        if busy:
            detail += f", {busy} busy redraw attempts"
        yield f"Highway worker by last sample, {backoffs} redraw backoffs{detail}"
    if "codebook mismatch" in text:
        yield "WARNING native codebook path disabled after mismatch"
    if re.search(r"Menu chunk reads .+disabled after mismatch", text):
        yield "WARNING original stream reads restored after mismatch"
    gaps = re.findall(r"world gap max (\d+) us, other gap max (\d+) us", text)
    if gaps:
        world, other = (max(map(int, values)) / 1000 for values in zip(*gaps))
        yield f"Peak gaps across stage samples, {world:.1f} ms before world, {other:.1f} ms before other frames"


def song_rates(text, start_ms=0, end_ms=None):
    """Group advancing intervals within one screen, ignoring count-ins, pauses and seeks."""
    prev = None
    for line in text.splitlines():
        if line.startswith("Entering ") or HEADER.match(line):
            prev = None
        match = GAME_CLOCK.search(line)
        if not match:
            continue
        sample = tuple(map(int, match.groups()))
        if prev and prev[0] >= start_ms and (end_ms is None or sample[0] <= end_ms):
            song, wall, blocks, drains = (a-b for a, b in zip(sample, prev))
            if 0 < song <= 2*wall and blocks >= 0 and drains >= 0:
                yield song, wall, drains
        prev = sample


def render_summary(section):
    # The title can tick twice for one world/overlay pair. Multiplying each
    # batch separately preserves the correlation of cost and reuse rate.
    batches = [(float(rate), int(n), int(us)) for rate, n, us in SAMPLE.findall(section)
               if 0 <= int(n) <= 60]
    if not batches:
        return None
    swaps = median(rate for rate, _, _ in batches)
    renders = median(rate * n / 60 for rate, n, _ in batches)
    costs = [us / 1000 for _, n, us in batches if n]
    return len(batches), swaps, renders, median(costs) if costs else None


def screen_sections(session, names):
    """Join visits without carrying frames through the next screen entry."""
    sections = re.split(r"^Entering (\w+)[^\n]*\n?", session, flags=re.M)
    return "\n".join(body for name, body in zip(sections[1::2], sections[2::2]) if name in names)


def report_frames(label, section):
    summary = render_summary(section)
    if summary:
        n, swaps, renders, cost = summary
        detail = f", {cost:.2f} ms per raster" if cost is not None else ""
        print(f"  {label}, {n} intervals, median {swaps:.1f} swaps/s, "
              f"about {renders:.1f} fresh renders/s{detail}")


def gpu_summary(session):
    """Distinguish a device probe from completed gameplay submissions."""
    notes = []
    contact = re.findall(r"^Contact shading unavailable\..*", session, re.M)
    if contact:
        notes.append(contact[-1])
    reports = re.findall(r"^Vulkan frames .*", session, re.M)
    status = re.findall(r"^Vulkan (?:off\.|disabled\.|starting|device |ready,|disabled before).*", session, re.M)
    if not reports and not status:
        return notes
    if reports:
        # GPU reports run independently of the song clock and include menus.
        # Depth contact passes are distinct from guest shadow requests.
        lighting = GPU_LIGHTING.search(reports[-1])
        if lighting:
            notes.append(reports[-1][:lighting.start()])
            lit, filtered, passes = lighting.groups()
            contact_count = f", {passes} depth contact passes" if passes is not None else ""
            notes.append(f"GPU totals at last report, {lit} lit draws, {filtered} filtered draws{contact_count}")
        else:
            notes.append(reports[-1])
        # Since 0.18 the menu itself can submit many GPU frames. A
        # successful trip to the library alone says nothing about a song.
        split = re.search(r"^Vulkan frames (\d+), .*?venues (\d+), menu overlays (\d+),", reports[-1])
        if split:
            total, venues, menus = map(int, split.groups())
            # Direct VI can have one submitted frame still in flight,
            # while the first counter covers only completed GPU frames.
            if total+1 >= menus:
                notes.append(f"GPU submissions at last report, {menus} menu, at least {max(0,total-menus)} stage, "
                             f"{venues} venue updates")
    if status:
        latest = status[-1]
        errors = re.findall(r"^Vulkan driver .*", session, re.M)
        if errors:
            notes.append(errors[-1])
        if "disabled." in latest:
            reason = session.partition(latest)[2].lstrip("\r\n").splitlines()
            notes.append(latest + (" (" + reason[0] + ")" if reason else ""))
        elif not reports:
            notes.append(latest)
            if "off." not in latest and "disabled before" not in latest:
                notes.append("No completed Vulkan gameplay frames logged")
    return notes


def last_session(text):
    # Device discovery happens in the launcher in 0.17. Preserve its
    # diagnostics for this launch only, including on later guest restarts.
    markers = list(HEADER.finditer(text))
    if not markers:
        return text
    current = markers[-1]
    session = text[current.start():]
    if current.group().startswith(GAME):
        for i in range(len(markers)-2, -1, -1):
            if markers[i].group().startswith("NX2 "):
                preflight = text[markers[i].start():markers[i+1].start()]
                return preflight + session
    return session


def last_played(text):
    """The user may reopen the launcher to exit, without starting another game."""
    starts = [m.start() for m in HEADER.finditer(text) if m.group().startswith(GAME)]
    if not starts:
        return last_session(text)
    end = next((m.start() for m in HEADER.finditer(text) if m.start() > starts[-1]),len(text))
    return last_session(text[:end])


def inspect(path, start_ms=0, end_ms=None):
    text = path.read_text(encoding="utf-8-sig", errors="replace")
    # The console appends to its log. Never join separate launches into a pass.
    session = last_session(text)
    if not re.search(r"^(?:(?:slopband3|Bandswitch) NX2|RB3Nx2) ",session,re.M):
        played = last_played(text)
        if played != session:
            print("  Latest launcher did not start a game. Showing the last game session.")
            for note in gpu_summary(session):
                if "No completed" not in note:
                    print("  Launcher only, " + note)
            session = played
    screens = tuple(re.findall(r"^Entering (\w+)", session, re.M))
    mode = re.search(r"^Menu graphics (fast|animated)$", session, re.M)
    mode = mode[1] if mode else "unknown"
    print(f"{path} ({mode}, latest session with game data if available)")
    for note in gpu_summary(session):
        print("  " + note)
    for note in stage_work(session):
        print("  " + note)
    saved = re.findall(r"native palettes (\d+), constant batches saved (\d+), face packets saved (\d+)", session)
    if saved:
        palettes, constants, faces = saved[-1]
        print(f"  Xbox work avoided by last sample, {palettes} palettes, "
              f"{constants} constant batches, {faces} face packets")
    print("  " + " -> ".join(screens or ("no screen entry",)))
    idle = session.partition("Entering first_time_calibration")[2]
    idle = idle.split("Menu dialog closed")[0].split("Entering main_hub_screen")[0]
    report_frames("Calibration", idle)
    events = [line for line in session.splitlines() if line.startswith(
        ("Menu transition ended", "Menu still loading", "Menu waiting", "Menu dialog closed",
         "Elapsed ", "First decoded movie to intro ", "Software renderer worker", "Boot completed "))]
    for line in events:
        print("  " + line)
    audio = re.findall(r"^Audio at (\w+) (\d+) blocks, (\d+) drains$", session, re.M)
    for (a, start, lost), (b, stop, rest) in zip(audio, audio[1:]):
        blocks, drains = int(stop)-int(start), int(rest)-int(lost)
        if blocks > 0 and drains >= 0:
            print(f"  Audio from {a} to {b}, {blocks} blocks, {drains} drains")
    # Closing Deluxe's welcome panel returns to the hub without another
    # UIScreen::Enter notification. Its samples belong to the same scene.
    for names, label in ((("main_hub_screen", "dx_welcome_screen"), "Hub / welcome"),
                         (("song_select_screen",), "Library"), (("part_difficulty_screen",), "Instrument"),
                         (("game_screen",), "Stage")):
        report_frames(label, screen_sections(session,names))
    # Drain counts are cumulative. Pump gaps cover only the latest interval.
    # Device startup can include a long gap before the first visible menu.
    reports = re.findall(r"^Audio blocks (\d+), queue drains (\d+), target (\d+), "
                         r"longest pump gap (\d+) ms", session, re.M)
    if reports:
        total, drains, depth, gap = reports[-1]
        print(f"  Last audio report at {total} blocks, {drains} total drains, target {depth}, "
              f"longest gap in latest interval {gap} ms")
    outfits = re.findall(r", outfits (\d+), outfit hits (\d+), material fallbacks (\d+)", session)
    if outfits:
        built, reused, fallback = outfits[-1]
        print(f"  Last outfit sample, {built} resolved, {reused} reused, {fallback} fallbacks")
    held = re.findall(r"held scanouts (\d+)", session)
    if held:
        print(f"  Held world images eligible for reuse, {held[-1]}")
    if start_ms or end_ms is not None:
        stop = f"{end_ms} ms" if end_ms is not None else "the end"
        print(f"  Advancing song statistics below use complete intervals from {start_ms} ms to {stop}")
    intervals = list(song_rates(session, start_ms, end_ms))
    if intervals:
        song, wall, drains = map(sum, zip(*intervals))
        print(f"  {len(intervals)} advancing stage intervals, {song/1000:.1f} s song in "
              f"{wall/1000:.1f} s wall time ({song/wall:.3f}x), {drains} queue drains")
    stage = list(stage_rates(session, start_ms, end_ms))
    if stage:
        _, wall, _, venues, panels = map(sum, zip(*stage))
        print(f"  Fast mode stage, {1000*venues/wall:.1f} venue updates/s, "
              f"{1000*panels/wall:.1f} live overlays/s over {wall/1000:.1f} s")
    lighting = list(lighting_windows(session, start_ms, end_ms))
    if lighting:
        print(f"  Stage lighting over {len(lighting)} advancing intervals, "
              + lighting_summary(map(sum, zip(*lighting))))
    paced = list(highway_windows(session, start_ms, end_ms, include_worker=True))
    if paced:
        wall, base, extra, p95, longest, wait, holds, worker = zip(*paced)
        seconds = sum(wall)/1000
        print(f"  Paced highway submissions, {sum(base)/seconds:.1f} fresh/s + {sum(extra)/seconds:.1f} redraws/s"
              f" = {(sum(base)+sum(extra))/seconds:.1f}/s over {seconds:.1f} s")
        print(f"  Highway submit gaps, median window p95 {median(p95)/1000:.1f} ms, "
              f"longest {max(longest)/1000:.1f} ms, peak redraw wait {max(wait)/1000:.2f} ms, "
              f"{sum(holds)} backoffs")
        note = worker_summary(worker)
        if note:
            print("  " + note)
    windows = list(track_windows(session, start_ms, end_ms))
    if windows:
        p95, worst, *counters = zip(*windows)
        hits, misses, split, recovered, draws, quads, rejected = map(sum, counters)
        print(f"  Fresh foreground gaps over {len(windows)} advancing windows, "
              f"median window p95 {median(p95)/1000:.1f} ms, worst {max(worst)/1000:.1f} ms")
        print(f"  Track notifications within those windows, {hits} hits and {misses} misses, "
              f"{split} parallel draws, {recovered} recovered panels")
        print(f"  Particle systems, {draws} drawn, {quads} quads, {rejected} rejected")
    stops = [line for line in session.splitlines() if line.startswith("Stopped at guest")]
    if stops:
        print("  " + stops[-1])
    return mode, screens, session


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("logs", type=Path, nargs="+")
    cli.add_argument("--start-ms", type=int, default=0, help="first song time for advancing intervals")
    cli.add_argument("--end-ms", type=int, help="last song time for advancing intervals")
    cli.add_argument("--compare", action="store_true", help="require a complete Animated and Fast round trip")
    args = cli.parse_args()
    if args.start_ms < 0 or (args.end_ms is not None and args.end_ms <= args.start_ms):
        cli.error("choose a nonnegative start and a later end time")
    runs = [inspect(path, args.start_ms, args.end_ms) for path in args.logs]
    if not args.compare:
        return
    if len(runs) != 2 or {mode for mode, _, _ in runs} != {"fast", "animated"}:
        cli.error("supply one log for each menu mode")
    paths = []
    for mode, screens, log in runs:
        i = 0
        for j, screen in enumerate(screens):
            if screen == ROUTE[i]:
                i += 1
                if i == len(ROUTE):
                    paths.append(screens[:j+1])
                    break
        else:
            cli.error(f"{mode} did not reach {ROUTE[i]}")
        if "Menu waiting for input  Press A to continue" not in log:
            cli.error(f"{mode} did not report Continue focus")
        captured = "Menu backdrop captured" in log
        if captured != (mode == "fast"):
            cli.error(f"unexpected background capture state in {mode}")
    if paths[0] != paths[1]:
        cli.error("the screen sequences differed")
    print("PASS matching screen order through the first library visit and return")


if __name__ == "__main__":
    main()
