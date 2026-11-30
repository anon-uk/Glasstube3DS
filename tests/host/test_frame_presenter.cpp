// Host unit tests for source/scenes/frame_presenter.hpp (Glasstube 3-slot vsync presenter).
// Build: c++ -std=c++17 -O2 -Wall -Wextra -I source tests/host/test_frame_presenter.cpp -o /tmp/test_frame_presenter && /tmp/test_frame_presenter
#include "scenes/frame_presenter.hpp"
#include <cstdio>

static int failed = 0;
static void check(bool ok, const char *what) {
	if (!ok) {
		printf("FAIL: %s\n", what);
		failed++;
	}
}

int main() {
	using P = glasstube::FramePresenter<3>;

	// 1. Initial empty state
	{
		P p;
		P::Slot s;
		bool more = true;
		check(p.pick(0.0, &s, &more) == -1, "empty pick returns -1");
		check(!more, "empty pick sets more=false");
	}

	// 2. Acquire/publish up to 3 slots, 4th acquire returns -1
	{
		P p;
		uint32_t g0 = 0, g1 = 0, g2 = 0, g3 = 0;
		int i0 = p.acquire(&g0);
		check(i0 == 0 && g0 == 0, "acquire slot 0");
		check(p.publish(i0, 0.033, 640, 360, g0), "publish slot 0");

		int i1 = p.acquire(&g1);
		check(i1 == 1 && g1 == 0, "acquire slot 1");
		check(p.publish(i1, 0.066, 640, 360, g1), "publish slot 1");

		int i2 = p.acquire(&g2);
		check(i2 == 2 && g2 == 0, "acquire slot 2");
		check(p.publish(i2, 0.100, 640, 360, g2), "publish slot 2");

		check(p.acquire(&g3) == -1, "4th acquire returns -1 while all 3 queued");

		// First pick shows slot 0 immediately even if clock < pts (shown < 0)
		P::Slot s;
		bool more = false;
		check(p.pick(0.0, &s, &more) == 0, "first pick shows slot 0");
		check(s.pts == 0.033 && s.width == 640 && s.height == 360, "slot 0 metadata snapshot");
		check(more, "more=true with 2 frames queued");

		// Still all 3 slots in use (0 shown/gpu, 1 & 2 queued)
		check(p.acquire(&g3) == -1, "acquire still -1 while 0 shown and 1,2 queued");

		// Clock hasn't reached slot 1 yet (0.066 - 0.008 = 0.058): stays on slot 0
		check(p.pick(0.050, &s, &more) == 0, "pick before pts-SHOW_LEAD keeps slot 0");
		check(more, "more still true");

		// Clock reaches slot 1: advances to slot 1, freeing slot 0
		check(p.pick(0.060, &s, &more) == 1, "pick at pts-SHOW_LEAD advances to slot 1");
		check(s.pts == 0.066, "slot 1 pts");
		check(more, "more=true with slot 2 queued");

		// Slot 0 is now free to acquire
		check(p.acquire(&g3) == 0, "slot 0 recycled after GPU moved to slot 1");
	}

	// 3. GPU-slot protection across reset() (seek / new video)
	{
		P p;
		uint32_t g = 0;
		int i0 = p.acquire(&g);
		p.publish(i0, 1.0, 854, 480, g);
		P::Slot s;
		bool more = false;
		check(p.pick(1.0, &s, &more) == 0, "GPU is now drawing slot 0");

		// Decode thread calls reset() while GPU is still drawing slot 0
		p.reset();

		// Stale publish with old generation must be rejected
		check(!p.publish(1, 1.033, 854, 480, g), "stale generation publish rejected");

		// Next acquire MUST NOT return slot 0 while GPU hasn't picked a new frame!
		uint32_t g_new = 0;
		int next1 = p.acquire(&g_new);
		check(g_new == g + 1, "generation incremented on reset");
		check(next1 != 0 && next1 >= 0, "reset keeps gpu_slot 0 reserved");
		check(p.publish(next1, 10.0, 854, 480, g_new), "publish post-seek frame");

		int next2 = p.acquire(&g_new);
		check(next2 != 0 && next2 != next1 && next2 >= 0, "second post-seek acquire also avoids gpu_slot 0");
		check(p.publish(next2, 10.033, 854, 480, g_new), "publish second post-seek frame");

		// All 3 slots busy: 0 held by GPU, next1 & next2 queued
		check(p.acquire(&g_new) == -1, "cannot overwrite gpu_slot 0 before next pick");

		// Main thread starts next frame (after C3D_FrameBegin) and calls pick():
		// picks next1, releasing gpu_slot 0!
		check(p.pick(10.0, &s, &more) == next1, "pick switches GPU to post-seek slot");
		check(s.pts == 10.0, "post-seek slot pts");
		check(p.acquire(&g_new) == 0, "slot 0 is finally free after next pick()");
	}

	// 4. Empty pick after reset() also releases gpu_slot (when no new frame is ready yet)
	{
		P p;
		uint32_t g = 0;
		int i0 = p.acquire(&g);
		p.publish(i0, 1.0, 640, 360, g);
		P::Slot s;
		bool more = false;
		check(p.pick(1.0, &s, &more) == 0, "GPU drawing slot 0");
		p.reset();
		check(p.pick(1.0, &s, &more) == -1, "empty pick after reset returns -1");
		check(p.acquire(&g) == 0, "slot 0 released once main thread drew empty frame");
	}

	printf(failed ? "FAIL (%d)\n" : "ALL PASS\n", failed);
	return failed ? 1 : 0;
}
