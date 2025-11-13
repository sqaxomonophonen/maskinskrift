#ifndef BITMAP_H

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>

#define WORD_SIZE_LOG2 (6)

#define WORD_SIZE (1 << WORD_SIZE_LOG2)

#if WORD_SIZE_LOG2 == 6
typedef uint64_t bitmap_word;
#else
#error "unimplemented word size"
#endif

struct bitmap {
	int width;
	int height;
	bitmap_word* data;
};

static inline int bitmap_num_words_per_row(struct bitmap* bitmap)
{
	return (bitmap->width+WORD_SIZE-1) >> WORD_SIZE_LOG2;
}

static void bitmap_init(struct bitmap* bitmap, int width, int height)
{
	memset(bitmap, 0, sizeof *bitmap);
	bitmap->width = width;
	bitmap->height = height;
	bitmap->data = (bitmap_word*)calloc(bitmap_num_words_per_row(bitmap) * height, sizeof(bitmap_word));
}

static void bitmap_load_from_pbm(struct bitmap* bitmap, const char* filename)
{
	FILE* f = fopen(filename, "rb");
	assert((f != NULL) && "could not open pbm");
	fscanf(f, "P4\n");
	assert(ftell(f)==3 && "no P4 header in pbm");
	int width=-1, height=-1;
	fscanf(f, "%d %d\n", &width, &height);
	assert(ftell(f)>=7 && "no width/height?");

	const int bytes_per_row = ((width+7)>>3);
	const int num_bytes = bytes_per_row * height;
	static uint8_t* bytes_buf;
	static size_t bytes_bufsz;
	if (bytes_bufsz < num_bytes) {
		bytes_buf = (uint8_t*) realloc(bytes_buf, num_bytes);
		assert(bytes_buf != NULL);
		bytes_bufsz = num_bytes;
	}
	assert(1 == fread(bytes_buf, num_bytes, 1, f));
	fclose(f);

	bitmap_init(bitmap, width, height);

	const int bytes_per_word = 1 << (WORD_SIZE_LOG2-3);
	const int num_words_per_row = bitmap_num_words_per_row(bitmap);
	uint8_t* ps = bytes_buf;
	int iy0=0;
	for (int y=0; y<height; ++y) {
		for (int xb=0; xb<bytes_per_row; ++xb) {
			const uint8_t s = *(ps++);
			const int bitmap_index = iy0 + (xb >> (WORD_SIZE_LOG2-3));
			const int byte_pos = bytes_per_word - 1 - (xb & (bytes_per_word-1));
			bitmap->data[bitmap_index] |= (((bitmap_word)s) << (byte_pos << 3));
		}
		iy0 += num_words_per_row;
	}
	assert((ps-bytes_buf) == num_bytes);
}

static inline int bitmap_valid_coord(struct bitmap* bitmap, int x, int y)
{
	if (!((0 <= x) && (x < bitmap->width)))  return 0;
	if (!((0 <= y) && (y < bitmap->height))) return 0;
	return 1;
}

static inline int bitmap_safe_get_pixel(struct bitmap* bitmap, int x, int y)
{
	if (!bitmap_valid_coord(bitmap, x, y)) return 0;
	const int index = (x >> WORD_SIZE_LOG2) + y*bitmap_num_words_per_row(bitmap);
	const int mask_shift = (WORD_SIZE - 1 - (x & (WORD_SIZE-1)));
	const bitmap_word mask = 1ULL << mask_shift;
	return (bitmap->data[index] & mask) ? 1 : 0;
}

static inline void bitmap_safe_put_pixel(struct bitmap* bitmap, int x, int y, int v)
{
	if (!bitmap_valid_coord(bitmap, x, y)) return;
	const int index = (x >> WORD_SIZE_LOG2) + y*bitmap_num_words_per_row(bitmap);
	const int mask_shift = (WORD_SIZE - 1 - (x & (WORD_SIZE-1)));
	const bitmap_word mask = 1ULL << mask_shift;
	if (v) {
		bitmap->data[index] |= mask;
	} else {
		bitmap->data[index] &= ~mask;
	}
}

static void bitmap_crop(struct bitmap* dst, struct bitmap* src, int x0, int y0, int w, int h)
{
	bitmap_init(dst, w,h);
	for (int y=0; y<h; ++y) {
		for (int x=0; x<w; ++x) {
			bitmap_safe_put_pixel(dst, x, y, bitmap_safe_get_pixel(src, x0+x, y0+y));
		}
	}
}

struct intmap {
	int width;
	int height;
	int* data;
};

static void intmap_free(struct intmap* intmap)
{
	if (intmap->data != NULL) free(intmap->data);
	memset(intmap, 0, sizeof *intmap);
}

static void intmap_init(struct intmap* intmap, int width, int height)
{
	memset(intmap, 0, sizeof *intmap);
	intmap->width = width;
	intmap->height = height;
	intmap->data = (int*)calloc(width*height, sizeof *intmap->data);
}


static void bitmap_correlate_slow(struct intmap* dst, int x, int y, int w, int h, struct bitmap* operand, struct bitmap* kernel)
{
	//intmap_free(dst);
	intmap_init(dst, w, h);
	assert((dst->width == w) && (dst->height == h));
	int* dp = dst->data;
	const int kw = kernel->width;
	const int kh = kernel->height;
	printf("%d x %d   %d x %d\n", w, h, kw, kh);
	for (int dy=0; dy<h; ++dy) {
		for (int dx=0; dx<w; ++dx) {
			int accumulator = 0;

			for (int ky=0; ky<kh; ++ky) {
				for (int kx=0; kx<kw; ++kx) {
					accumulator += bitmap_safe_get_pixel(operand, x+dx+kx, y+dy+ky) ^ bitmap_safe_get_pixel(kernel, kx, ky);
				}
			}

			*(dp++) = accumulator;
		}
	}
}

static void bitmap_free(struct bitmap* bitmap)
{
	if (bitmap->data != NULL) free(bitmap->data);
	memset(bitmap, 0, sizeof *bitmap);
}

#define BITMAP_H
#endif
