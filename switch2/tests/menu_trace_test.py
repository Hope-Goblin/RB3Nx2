#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic stage clock regression with count-in, pause, rewind and relaunch."""
from menu_trace import render_summary, song_rates, stage_rates, track_windows, gpu_summary, last_session, last_played, stage_work
from menu_trace import screen_sections, highway_windows, lighting_windows, lighting_summary, worker_summary


def line(song, wall, drains):
    return f"Scene 640x360, song clock {song} ms at {wall} ms, audio {wall // 5} blocks, {drains} drains"


def test_worker():
    def sample(n, backoffs, late=None, slow=None):
        base = (line(1000*n, 1000*n, 0) + f", highway fresh {30*n}, redraws {15*n}, "
                f"highway submit p95 23000 us, longest 45000 us, redraw wait max 800 us, "
                f"redraw backoffs {backoffs}")
        return base if late is None else base + f", late redraws {late}, slow redraws {slow}"

    run = "\n".join([sample(0, 2), sample(1, 3, 7, 1), sample(2, 3, 10, 3),
                     sample(3, 4, 0, 0), sample(4, 6, 0, 0), sample(5, 1, 3, 1),
                     "Scene 640x360, no song clock", sample(6, 1, 9, 7)])
    batches = list(highway_windows(run, include_worker=True))
    assert [row[6:] for row in batches] == [(1, ()), (0, (3, 2)), (2, (0, 0))]
    assert [row[2] for row in batches] == [15, 15, 15]  # slow submissions already counted
    assert list(highway_windows(run, 1000, 2000, include_worker=True)) == [batches[1]]
    assert list(highway_windows(run)) == [row[:7] for row in batches]
    assert "slow" not in next(stage_work(sample(1, 0)))
    assert "0 late slots skipped, 0 slow submissions" in next(stage_work(sample(1, 0, 0, 0)))
    assert worker_summary([(), ()]) is None
    assert "busy" not in worker_summary([row[-1] for row in batches])
    mixed = "\n".join([sample(1, 1, 0, 1), sample(2, 1, 2, 1) + ", busy redraws 5",
                       sample(3, 2, 4, 2) + ", busy redraws 8",
                       sample(4, 2, 4, 2) + ", busy redraws 0"])
    worker = [row[-1] for row in highway_windows(mixed, include_worker=True)]
    assert worker == [(2, 0), (2, 1, 3)]
    assert "3 busy redraw attempts (reported in 1/2 intervals)" in worker_summary(worker)
    assert "0 busy redraw attempts" in next(stage_work(mixed))
    print("PASS worker deltas, skipped slots, slow submissions, missing samples and counter resets")


def test_lighting():
    def sample(song, wall, n):
        return (line(song, wall, 1) + f", lit passes {8*n}, points {7*n}, boxes {5*n}, "
                f"AO {4*n}, shadow requests {3*n}, UV transforms {2*n}, "
                f"shader matches {9*n}/{10*n}, lighting fallbacks {n}")

    records = [
        sample(0, 100, 30), sample(1000, 1100, 32), sample(1000, 2100, 40),
        sample(2000, 3100, 41), sample(3000, 4100, 2), line(4000, 5100, 1),
        sample(5000, 6100, 7), "Entering game_screen", sample(6000, 7100, 10),
        sample(6200, 7300, 11).replace("1 drains", "0 drains"),
        sample(1000, 7800, 20), "RB3Nx2 0.26.2 startup", sample(2000, 8800, 30)
    ]
    run = "\n".join(records)
    one = (8, 7, 5, 4, 3, 2, 9, 10, 1)
    assert list(lighting_windows(run)) == [tuple(2*x for x in one), one]
    assert list(lighting_windows(run, 1000, 2000)) == [one]
    assert not list(lighting_windows(run, 1001, 2000))
    assert not list(lighting_windows(line(100, 100, 0)))
    assert "0/0 shader matches," in lighting_summary((0,)*9)
    assert "9/10 shader matches (90.0%)" in lighting_summary(one)
    assert "60 UV transforms, 30 lighting fallbacks" in next(stage_work(run))
    assert "17" in next(stage_work("menu HUD draws 20, partial scenes 17"))
    report = "Vulkan frames 120, draws 1000, lit draws 710, filtered draws 850"
    assert "contact" not in gpu_summary(report)[-1]
    assert "0 depth contact passes" in gpu_summary(report + ", contact passes 0")[-1]
    assert "45 depth contact passes" in gpu_summary(report + ", contact passes 45")[-1]
    assert not any("contact" in note for note in gpu_summary(report + ", contact passes 45\n" + report))
    failure = "Contact shading unavailable. No depth texture"
    assert failure in gpu_summary(failure + "\n" + report)
    print("PASS stage shader and UV counts, menu exclusion, independent contact reports and old logs")


def main():
    test_worker()
    test_lighting()

    def paced(song, wall, fresh, added):
        return (line(song, wall, 0) + f", highway fresh {fresh}, redraws {added}, highway submit p95 "
                "20500 us, longest 31000 us, redraw wait max 750 us, redraw backoffs 1")
    session = "\n".join([paced(0, 0, 1, 0), paced(1000, 1000, 42, 19), paced(1000, 1800, 42, 19),
                          paced(2000, 2800, 82, 39), "Entering game", paced(3000, 3800, 127, 54)])
    assert list(highway_windows(session, 500)) == [(1000, 40, 20, 20500, 31000, 750, 0)]
    assert list(highway_windows(session, 0, 1000)) == [(1000, 41, 19, 20500, 31000, 750, 0)]
    assert not list(highway_windows(line(2000, 3000, 0)))
    assert not list(stage_work("live venues 20/20"))
    counts = list(stage_work("promoted worlds 0, extra worlds 0, venue backoffs 0\n"
                             "promoted worlds 87, extra worlds 43, venue backoffs 1, "
                             "device binds saved 8, device states saved 7, instance uploads saved 6\n"
                             "codebook entries native 50, vectors native 33, book checks 256, book fallback 0\n"
                             "codebook mismatch disabled native path"))
    assert len(counts)==4 and "43 additional" in counts[0] and "7 state groups" in counts[1]
    assert "256 checks" in counts[2] and "disabled" in counts[3]
    extra = list(stage_work("menu backgrounds 30, menu world panels 24, menu world ticks 31, menu HUD draws 992\n"
                            "world gap max 72500 us, other gap max 15200 us\n"
                            "world gap max 41500 us, other gap max 23600 us"))
    assert len(extra)==2 and "24 extra panels on 31 world ticks" in extra[0]
    assert "72.5 ms before world, 23.6 ms before other frames" in extra[1]
    visits = "Entering hub\n1\nEntering welcome\n2\nEntering game\n3\nEntering hub\n4\n"
    assert screen_sections(visits, ("hub", "welcome")).split() == ["1","2","4"]
    assert not screen_sections(visits, ("browser",))
    reads = list(stage_work("Menu chunk reads native 48, checked 72, disabled after mismatch"))
    assert len(reads)==2 and "48 accelerated" in reads[0] and "restored" in reads[1]
    warm = "Vulkan ready, GPU self-test passed, warmup 300 ms\n"
    sample = "Vulkan frames 120, venues 56, draws 12345"
    off = "Vulkan disabled. Falling back to software\nno graphics queue"
    assert gpu_summary("") == []
    assert gpu_summary(warm)[-1].startswith("No completed Vulkan")
    assert gpu_summary(warm + "Vulkan frames 1\n" + sample) == [sample]
    menu = "Vulkan frames 120, direct presents 124, venues 0, menu overlays 120, draws 8400"
    assert "120 menu, at least 0 stage, 0 venue updates" in gpu_summary(menu)[-1]
    assert "121 menu, at least 0 stage" in gpu_summary(menu.replace("overlays 120","overlays 121"))[-1]
    mix = "Vulkan frames 240, direct presents 255, venues 50, menu overlays 141, draws 18000"
    assert "141 menu, at least 99 stage, 50 venue updates" in gpu_summary(menu+"\n"+mix)[-1]
    assert "no graphics queue" in gpu_summary(warm + sample + "\n" + off)[-1]
    header = "NX2 0.26.2 | Private ARM64 game module linked\n"
    game = "RB3Nx2 0.26.2 startup\n"
    error = "Vulkan driver Native GPU runtime failed\n"
    prior = header + warm + game + sample + "\n"
    recent = header + error + off + "\n" + game
    assert last_session(prior + recent) == recent
    assert gpu_summary(last_session(prior + recent))[0] == error.strip()
    assert last_session(prior + game) == header + warm + game
    assert last_session(prior + header) == header
    assert last_played(prior + "\n" + header + warm) == prior + "\n"
    assert last_played(prior + "\n" + recent + header) == recent
    assert last_played(header + warm) == header + warm
    print("PASS GPU activation, startup-only and fallback reports")
    records = [
        "Entering game_screen", line(-1800, 500, 0), line(1200, 3500, 1),
        line(4200, 6500, 3), line(4200, 9600, 3), line(6150, 11600, 3),
        line(100, 12600, 3), line(2200, 15500, 4),
        "Entering lose_screen", "Entering sync_audio_net_screen",
        line(2300, 17500, 4), line(19000, 18500, 4),
        line(21000, 20500, 1), line(23000, 22000, 1),
    ]
    assert list(song_rates("\n".join(records))) == [
        (3000, 3000, 2), (1950, 2000, 0), (2100, 2900, 1), (2000, 1500, 0)
    ]
    assert list(song_rates("Entering main_hub_screen\n")) == []
    def stage(song, time, worlds, panels):
        return f"venue frames {worlds}, live stage overlays {panels}, " + line(song, time, 1)

    samples = "\n".join([
        stage(-500, 0, 0, 0), stage(0, 500, 2, 2), stage(1000, 1500, 7, 20),
        stage(1000, 2400, 8, 21), stage(1800, 3200, 11, 35),
        "Entering game_screen", stage(2220, 3600, 15, 70), stage(2700, 4200, 10, 73),
        "slopband3 NX2 0.14.0 startup", stage(2800, 4300, 11, 74)
    ])
    assert list(stage_rates(samples)) == [(1000,1000,0,5,18), (800,800,0,3,14)]
    assert list(stage_rates(samples, 100, 1800)) == [(800,800,0,3,14)]
    assert list(stage_rates(samples, 100, 1799)) == []
    assert list(song_rates(samples, 100, 1800)) == [(800,800,0)]
    assert list(song_rates(samples, 100, 1799)) == []
    print("PASS stage refresh and live overlay counters, pause, entry, relaunch and window")
    def track(song, wall, n):
        return (f"fresh gap p95 45000 us, worst 81000 us, track hits {n}, track misses {n*2}, "
                f"parallel track {n*3}, recovered panels 0, particle draws {n*4}, "
                f"quads {n*5}, rejected 0, " + line(song, wall, 1))
    advances = "\n".join([
        track(-200, 1000, 1), track(2000, 3200, 2), track(4000, 5200, 3),
        track(4000, 7200, 4), "Entering game_screen", track(6000, 9200, 6),
        track(8000, 11200, 2), line(10000, 13200, 1), track(12000, 15200, 7),
        "RB3Nx2 0.26.2 startup", track(14000, 17200, 8)])
    assert list(track_windows(advances)) == [(45000,81000,1,2,3,0,4,5,0)]
    assert list(track_windows(samples)) == []
    assert list(track_windows(advances, 2000, 4000)) == list(track_windows(advances))
    assert list(track_windows(advances, 2001, 4000)) == []
    assert list(track_windows(advances, 2000, 3999)) == []
    print("PASS fresh gap and track diagnostics exclude paused, missing and reset batches")
    def scene(rate, count, us):
        return f"last 60 swaps {rate} FPS, {count} rasterized, mean raster {us} us\n"

    assert render_summary("No frame data") is None
    assert render_summary(scene("7.2", 30, 18000)) == (1, 7.2, 3.6, 18)
    assert render_summary(scene(12, 0, 0)) == (1, 12, 0, None)
    assert render_summary(scene(40, 15, 8000) + scene(10, 60, 30000) +
                          scene(20, 30, 11000) + scene(60, 61, 1000)) == (3, 20, 10, 11)
    print("PASS swap and software render rates, held frames and invalid counters")
    print("PASS song clock intervals, pause, rewind, seek, screen change and counter reset")


if __name__ == "__main__":
    main()
