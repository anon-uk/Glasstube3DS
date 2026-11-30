// Host check for source/ui/draw/tile565.hpp against a per-pixel reference of the PICA200 8x8 Morton tiling.
// Build: c++ -std=c++14 -O2 -I source tests/host/test_tile565.cpp -o /tmp/test_tile565 && /tmp/test_tile565
#include "ui/draw/tile565.hpp"
#include <cstdio>
#include <cstdlib>
#include <vector>

static uint32_t morton(uint32_t x, uint32_t y) {
	uint32_t r = 0;
	for (int b = 0; b < 3; b++) {
		r |= ((x >> b) & 1) << (2 * b);
		r |= ((y >> b) & 1) << (2 * b + 1);
	}
	return r;
}

static int run(int tex_w, int tex_h, int stride, int rows_avail, int src_x, int width, int height) {
	std::vector<uint16_t> src((size_t)stride * rows_avail);
	for (size_t i = 0; i < src.size(); i++) {
		src[i] = (uint16_t)(rand() & 0xFFFF);
	}
	std::vector<uint16_t> got((size_t)tex_w * tex_h, 0xDEAD), want((size_t)tex_w * tex_h, 0xDEAD);
	int cols = tile565::copy_linear_to_tiled(got.data(), tex_w, tex_h, src.data(), stride, rows_avail, src_x, width,
	                                         height);
	int rows = height > tex_h ? tex_h : height;
	int rows_full = ((rows + 7) & ~7);
	if (rows_full > rows_avail) rows_full = rows_avail > rows ? rows_avail : rows;
	if (rows_full > tex_h) rows_full = tex_h;
	for (int y = 0; y < rows_full; y++) {
		for (int x = 0; x < cols; x++) {
			size_t d = (size_t)(y / 8) * (tex_w / 8) * 64 + (size_t)(x / 8) * 64 + morton(x & 7, y & 7);
			want[d] = src[(size_t)y * stride + src_x + x];
		}
	}
	// only rows < rows must match; rows in [rows, rows_full) are allowed padding
	int bad = 0;
	for (int y = 0; y < rows; y++) {
		for (int x = 0; x < cols; x++) {
			size_t d = (size_t)(y / 8) * (tex_w / 8) * 64 + (size_t)(x / 8) * 64 + morton(x & 7, y & 7);
			if (got[d] != want[d]) bad++;
		}
	}
	// nothing outside the written columns / tile rows may change
	for (int y = 0; y < tex_h; y++) {
		for (int x = 0; x < tex_w; x++) {
			size_t d = (size_t)(y / 8) * (tex_w / 8) * 64 + (size_t)(x / 8) * 64 + morton(x & 7, y & 7);
			bool inside = x < cols && y < ((rows + 7) & ~7);
			if (!inside && got[d] != 0xDEAD) bad++;
		}
	}
	printf("%s tex %dx%d stride %d rows %d x0 %d w %d h %d -> cols %d\n", bad ? "FAIL" : "PASS", tex_w, tex_h, stride,
	       rows_avail, src_x, width, height, cols);
	return bad ? 1 : 0;
}

int main() {
	int fail = 0;
	fail |= run(1024, 1024, 864, 480, 0, 854, 480);   // 480p (padded stride 864)
	fail |= run(1024, 1024, 640, 368, 0, 640, 360);   // 360p (height padded to 368)
	fail |= run(1024, 1024, 1280, 720, 0, 1280, 720); // 720p left part (clamped to 1024)
	fail |= run(256, 1024, 1280, 720, 1024, 256, 720); // 720p right part
	fail |= run(512, 256, 432, 240, 0, 426, 240);     // 240p
	fail |= run(256, 256, 256, 150, 0, 256, 145);     // odd height, padding rows readable
	fail |= run(256, 256, 256, 145, 0, 256, 145);     // odd height, no padding rows
	fail |= run(128, 128, 100, 64, 0, 100, 64);       // non-multiple-of-8 even width (trailing 4 px)
	fail |= run(128, 128, 102, 64, 0, 102, 64);       // non-multiple-of-8 even width (trailing 6 px)
	fail |= run(128, 128, 98, 61, 0, 98, 61);         // trailing 2 px + odd height
	fail |= run(512, 256, 430, 240, 0, 430, 240);     // non-multiple-of-8 stride with partial last tile
	fail |= run(128, 128, 100, 32, 2, 98, 32);        // non-zero even src_x with trailing 2 px
	// Verify returned cols covers the full requested even width (no silently dropped right-edge columns)
	std::vector<uint16_t> s100(100 * 16, 0x1234), d128(128 * 16, 0);
	if (tile565::copy_linear_to_tiled(d128.data(), 128, 16, s100.data(), 100, 16, 0, 100, 16) != 100) {
		printf("FAIL expected cols == 100 for stride 100\n");
		fail = 1;
	}
	printf(fail ? "SOME FAILED\n" : "ALL PASS\n");
	return fail;
}
