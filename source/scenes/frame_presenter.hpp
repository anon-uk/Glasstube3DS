#pragma once
// Glasstube: pure state machine for the multi-slot vsync video frame presenter.
//
// Keeps the GPU's currently drawn slot (`gpu_slot`) reserved even across a `reset()` (seek / new video) until the
// next `pick()` on the main thread (which runs after C3D_FrameBegin(C3D_FRAME_SYNCDRAW) has waited for the GPU to
// finish the previous frame). That guarantees the convert thread never overwrites a texture the GPU is still reading.
// Pure C++ with no 3DS headers so it can be unit-tested on the host (tests/host/test_frame_presenter.cpp).
#include <cstdint>

namespace glasstube {

template <int SLOTS = 3> struct FramePresenter {
	static_assert(SLOTS >= 2, "FramePresenter needs at least 2 slots");
	static constexpr double SHOW_LEAD = 0.008;    // a frame drawn now appears at the next vsync (~half a refresh later)
	static constexpr double UPLOAD_AHEAD = 0.045; // how far ahead of the audio clock the convert thread uploads

	struct Slot {
		double pts = 0;
		int width = 0;
		int height = 0;
	};

	Slot slot[SLOTS];
	int shown = -1;
	int gpu_slot = -1; // last slot handed to the GPU by pick(); only updated inside pick()
	int queue[SLOTS] = {};
	int queue_len = 0;
	uint32_t generation = 0;

	// Drop queued frames (seek, new video). A frame being uploaded for an old generation is discarded on publish.
	// `gpu_slot` remains reserved until the next pick() confirms the GPU is no longer reading it.
	void reset() {
		queue_len = 0;
		shown = -1;
		generation++;
	}

	// Returns a free slot index (neither shown, nor still held by the GPU, nor queued), or -1 if all slots are busy.
	// When `out_gen` is non-null, writes the current generation atomically with the slot acquisition.
	int acquire(uint32_t *out_gen = nullptr) const {
		if (out_gen) {
			*out_gen = generation;
		}
		for (int i = 0; i < SLOTS; i++) {
			bool used = (i == shown) || (i == gpu_slot);
			for (int q = 0; q < queue_len; q++) {
				if (queue[q] == i) {
					used = true;
					break;
				}
			}
			if (!used) {
				return i;
			}
		}
		return -1;
	}

	// Publishes an uploaded slot if its generation still matches. Returns true if queued, false if discarded.
	bool publish(int i, double pts, int width, int height, uint32_t gen) {
		if (i < 0 || i >= SLOTS || gen != generation || queue_len >= SLOTS) {
			return false;
		}
		slot[i].pts = pts;
		slot[i].width = width;
		slot[i].height = height;
		queue[queue_len++] = i;
		return true;
	}

	// Main thread, once per display frame (after C3D_FrameBegin): returns the slot index to draw (-1 if none yet),
	// writes its metadata snapshot to `*out_slot` (if valid), and sets `*more` when additional frames remain queued.
	int pick(double clock, Slot *out_slot, bool *more) {
		if (queue_len && (shown < 0 || clock < 0 || slot[queue[0]].pts <= clock + SHOW_LEAD)) {
			shown = queue[0];
			for (int q = 1; q < queue_len; q++) {
				queue[q - 1] = queue[q];
			}
			queue_len--;
		}
		gpu_slot = shown;
		if (out_slot && shown >= 0) {
			*out_slot = slot[shown];
		}
		if (more) {
			*more = queue_len > 0;
		}
		return shown;
	}
};

} // namespace glasstube
