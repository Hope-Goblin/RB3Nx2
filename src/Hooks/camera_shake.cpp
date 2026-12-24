// frame-rate independent camera shake

#include "generated/band3_init.h"
#include "src/settings.h"
#include <rex/logging.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include "src/Hooks/frame_pacing.h"
#include "src/Hooks/world_poll.h"

// log_shake_timing: once a second, compares the game time the shake saw
// with the wall clock. A ratio near 1 means TaskMgr::DeltaSeconds tracks real frame
// time; near refresh_rate / 60 means it counts fixed 60 Hz steps per frame.
static void LogShakeTiming(float dt) {
	using clock = std::chrono::steady_clock;
	static clock::time_point window_start = clock::now();
	static clock::time_point last_call = window_start;
	static double game_time = 0.0;
	static int frames = 0;

	auto now = clock::now();
	// several shots can shake in one frame; count each frame's delta once
	if (std::chrono::duration<double>(now - last_call).count() > 0.001) {
		game_time += dt;
		frames++;
	}
	last_call = now;

	double wall = std::chrono::duration<double>(now - window_start).count();
	if (wall >= 1.0) {
		REXLOG_INFO("Camera shake timing: {} frames, game {:.3f} s, wall {:.3f} s, ratio {:.2f}",
			frames, game_time, wall, game_time / wall);
		window_start = now;
		game_time = 0.0;
		frames = 0;
	}
}

// RndPostProc::Current's holder, and the post-proc's emulate_fps
static constexpr uint32_t kCurrentPostProc = 0x82CC27F0;
static constexpr uint32_t kPostProc_EmulateFps = 0x168;
static constexpr uint32_t kTaskMgr = 0x82E051A0;  // TheTaskMgr
// the shake a CamShot stands at, as its Shake copies it
static constexpr uint32_t kCamShot_Offset = 0x128;
static constexpr uint32_t kCamShot_Angle = 0x138;

// How many of the original's steps this call stands for. The original steps
// the shake once per call by 1/fps: the venue's emulate_fps (30 in most), or
// 60 without one, assuming it's called that often. It's called once per world
// poll (world_poll.h), every other frame at a venue's 30 but every frame with
// background_fps 60, which shook twice as fast: inside a poll this is the time
// since the last one over 1/fps (1 at the venue's own rate). Outside one, dt
// (the game's own frame delta, shared by every shot in a frame and 0 while
// paused) in 60 Hz frames.
static float StepsDue(uint8_t* base, float dt) {
	if (REXCVAR_GET(log_shake_timing)) LogShakeTiming(dt);
	if (const uint32_t frames = band3::world_poll::FramesSincePoll()) {
		float fps = 60.0f;
		if (const uint32_t pp = REX_LOAD_U32(kCurrentPostProc)) {
			const float emulate = std::bit_cast<float>(REX_LOAD_U32(pp + kPostProc_EmulateFps));
			if (emulate > 0) fps = emulate;
		}
		const double hz = band3::pacing::GameHz() > 0 ? band3::pacing::GameHz() : 60.0;
		return std::clamp(band3::world_poll::StepScale(frames, hz, fps), 0.0f, 16.0f);
	}
	return std::clamp(dt * 60.0f, 0.0f, 4.0f);
}

extern "C" void __imp__CamShot__Shake(PPCContext& ctx, uint8_t* base);

// CamShot::Shake(freq, amp, const Vector2& max_ang, Vector3& offset, Vector3& ang)
// takes one random step and copies the shot's shake to offset and ang. So the
// original runs as often as its own rate asks for, and a call in between only
// copies the last position. Up to four shots keep their fraction of a step, more
// than the game blends at once.
extern "C" REX_FUNC(CamShot__Shake) {
	if (!band3::settings::Startup().native_camera_shake) {
		__imp__CamShot__Shake(ctx, base);
		return;
	}
	struct Shot {
		uint32_t address = 0;
		float owed = 0;
	};
	static std::array<Shot, 4> shots;
	static size_t oldest = 0;

	PPCContext call = ctx;
	call.r3.u64 = kTaskMgr;
	TaskMgr__DeltaSeconds(call, base);
	const float due = StepsDue(base, float(call.f1.f64));

	auto shot = std::find_if(shots.begin(), shots.end(),
		[&](const Shot& it) { return it.address == ctx.r3.u32; });
	if (shot == shots.end()) {
		shot = shots.begin() + oldest;
		oldest = (oldest + 1) % shots.size();
		*shot = {ctx.r3.u32, 0.0f};
	}
	// A hair of slack, so that thirds and halves add up to whole steps.
	shot->owed += due + 1e-4f;
	const int steps = int(shot->owed);
	shot->owed -= float(steps);
	for (int i = 1; i < steps; ++i) {
		call = ctx;
		__imp__CamShot__Shake(call, base);
	}
	if (steps > 0) {
		__imp__CamShot__Shake(ctx, base);
		return;
	}
	for (uint32_t i = 0; i < 16; i += 4) {
		REX_STORE_U32(ctx.r7.u32 + i, REX_LOAD_U32(ctx.r3.u32 + kCamShot_Offset + i));
		REX_STORE_U32(ctx.r8.u32 + i, REX_LOAD_U32(ctx.r3.u32 + kCamShot_Angle + i));
	}
}
