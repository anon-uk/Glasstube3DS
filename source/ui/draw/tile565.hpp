#pragma once
// Glasstube: fast linear -> PICA200 tiled copy for 16-bit (RGB565) textures.
//
// The GPU samples textures stored as 8x8 tiles; inside a tile the pixels are in Morton (Z) order and tiles are laid
// out left to right, then tile row by tile row from the start of the texture data. The previous copy routine walked
// the frame two pixels at a time through a function call per 4 bytes plus a per-pixel index computation; this one
// moves a whole 8x8 tile per iteration with word loads/stores and precomputed offsets. Pure C++ with no 3DS headers so
// it can be checked on the host (tests/host/test_tile565.cpp).
#include <cstddef>
#include <cstdint>

namespace tile565 {

// word offset (in u32 = 2 pixels) inside an 8x8 tile of the pixel pair starting at (x, y), x even
constexpr uint32_t morton_pair_word(uint32_t x, uint32_t y) {
	// morton index of (x, y) for 3 bits each: x0 y0 x1 y1 x2 y2
	return ((x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3)) >> 1;
}

// Copies the `width` x `height` region starting at column `src_x` of a linear RGB565 image (`src`, `src_stride` pixels
// per row, `src_rows` rows readable) into the tiled texture `dst` (`tex_w` x `tex_h`, both multiples of 8).
// Columns are copied in whole tiles (width is rounded up to 8, clamped to the source stride and the texture); rows
// are rounded up to 8 where the source has them, otherwise the rest of the last tile row is left untouched.
// Requirements: src and dst 4-byte aligned, src_x and src_stride even.
// Returns the number of columns actually written (<= width rounded up to 8).
inline int copy_linear_to_tiled(uint16_t *dst, int tex_w, int tex_h, const uint16_t *src, int src_stride, int src_rows,
                                int src_x, int width, int height) {
	if (!dst || !src || tex_w <= 0 || tex_h <= 0 || width <= 0 || height <= 0 || src_x < 0 || src_x >= src_stride) {
		return 0;
	}
	int cols = (width + 7) & ~7;
	int max_cols = src_stride - src_x;
	if (max_cols > tex_w) {
		max_cols = tex_w;
	}
	if (cols > max_cols) {
		cols = max_cols & ~1; // keep every readable even pixel pair without reading past src_stride
	}
	int rows = height > tex_h ? tex_h : height;
	if (cols <= 0 || rows <= 0) {
		return 0;
	}

	static constexpr uint32_t W[8][4] = {
	    {morton_pair_word(0, 0), morton_pair_word(2, 0), morton_pair_word(4, 0), morton_pair_word(6, 0)},
	    {morton_pair_word(0, 1), morton_pair_word(2, 1), morton_pair_word(4, 1), morton_pair_word(6, 1)},
	    {morton_pair_word(0, 2), morton_pair_word(2, 2), morton_pair_word(4, 2), morton_pair_word(6, 2)},
	    {morton_pair_word(0, 3), morton_pair_word(2, 3), morton_pair_word(4, 3), morton_pair_word(6, 3)},
	    {morton_pair_word(0, 4), morton_pair_word(2, 4), morton_pair_word(4, 4), morton_pair_word(6, 4)},
	    {morton_pair_word(0, 5), morton_pair_word(2, 5), morton_pair_word(4, 5), morton_pair_word(6, 5)},
	    {morton_pair_word(0, 6), morton_pair_word(2, 6), morton_pair_word(4, 6), morton_pair_word(6, 6)},
	    {morton_pair_word(0, 7), morton_pair_word(2, 7), morton_pair_word(4, 7), morton_pair_word(6, 7)},
	};

	const int tiles_x = cols / 8;
	const int rem_pairs = (cols & 7) / 2; // 0..3 trailing pixel pairs when cols is not a multiple of 8
	const int tex_tiles_x = tex_w / 8;
	for (int ty = 0; ty * 8 < rows; ty++) {
		int band_rows = rows - ty * 8;
		if (band_rows > 8) {
			band_rows = 8;
		}
		// finish the last tile row from the source's padding rows when they exist (no visible effect, fewer branches)
		int readable = src_rows - ty * 8;
		if (band_rows < 8 && readable > band_rows) {
			band_rows = readable > 8 ? 8 : readable;
		}
		uint32_t *band = (uint32_t *)(dst + (size_t)ty * tex_tiles_x * 64);
		for (int y = 0; y < band_rows; y++) {
			const uint32_t *s = (const uint32_t *)(src + (size_t)(ty * 8 + y) * src_stride + src_x);
			const uint32_t w0 = W[y][0], w1 = W[y][1], w2 = W[y][2], w3 = W[y][3];
			uint32_t *d = band;
			for (int tx = 0; tx < tiles_x; tx++) {
				uint32_t a = s[0], b = s[1], c = s[2], e = s[3];
				d[w0] = a;
				d[w1] = b;
				d[w2] = c;
				d[w3] = e;
				s += 4;
				d += 32;
			}
			for (int p = 0; p < rem_pairs; p++) {
				d[W[y][p]] = s[p];
			}
		}
	}
	return cols;
}

} // namespace tile565
