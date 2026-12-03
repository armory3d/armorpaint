
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../sources/iron_image.h"
#include "../../sources/iron_image_write.h"
#include "../../sources/iron_lz4.h"

typedef struct image {
	void *data;
	int   width;
	int   height;
	int   comp;
	bool  is_hdr;
} gpu_texture_t;

static bool ends_with(const char *s, const char *end) {
	size_t len_s   = strlen(s);
	size_t len_end = strlen(end);
	return strncmp(s + len_s - len_end, end, len_end) == 0;
}

static uint8_t *read_file_bytes(const char *filename, int *out_len) {
	FILE *f = fopen(filename, "rb");
	if (f == NULL) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (sz <= 0) {
		fclose(f);
		return NULL;
	}
	uint8_t *buf = (uint8_t *)malloc((size_t)sz);
	if (buf == NULL || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
		free(buf);
		fclose(f);
		return NULL;
	}
	fclose(f);
	*out_len = (int)sz;
	return buf;
}

static gpu_texture_t read_png_jpg(const char *filename) {
	int            len   = 0;
	uint8_t       *raw   = read_file_bytes(filename, &len);
	int            width = 0, height = 0, n = 0;
	unsigned char *data = raw ? iron_image_load(raw, len, &width, &height, &n) : NULL;
	free(raw);
	gpu_texture_t img = {.data = data, .width = width, .height = height, .comp = n, .is_hdr = false};
	return img;
}

static gpu_texture_t read_hdr(const char *filename) {
	int      len   = 0;
	uint8_t *raw   = read_file_bytes(filename, &len);
	int      width = 0, height = 0, n = 0;
	float   *data = raw ? iron_image_loadf(raw, len, &width, &height, &n) : NULL;
	free(raw);
	gpu_texture_t img = {.data = data, .width = width, .height = height, .comp = n, .is_hdr = true};
	return img;
}

static inline uint8_t resize_linear_to_srgb(float f) {
	if (!(f > 0.0f)) {
		return 0;
	}
	if (f >= 1.0f) {
		return 255;
	}
	float s = f <= 0.0031308f ? f * 12.92f : 1.055f * powf(f, 1.0f / 2.4f) - 0.055f;
	int   v = (int)(s * 255.0f + 0.5f);
	return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline uint8_t resize_float_to_u8(float f) {
	if (!(f > 0.0f)) {
		return 0;
	}
	if (f >= 1.0f) {
		return 255;
	}
	return (uint8_t)(f * 255.0f + 0.5f);
}

static void resize_row_x(const uint8_t *in_row, int in_w, float *out_row, int out_w, const float *srgb) {
	const float alpha_eps = 1e-20f;
	for (int ox = 0; ox < out_w; ++ox) {
		double x0  = (double)ox * (double)in_w / (double)out_w;
		double x1  = (double)(ox + 1) * (double)in_w / (double)out_w;
		int    ix0 = (int)x0;
		int    ix1 = (int)ceil(x1) - 1;
		if (ix0 < 0) {
			ix0 = 0;
		}
		if (ix1 >= in_w) {
			ix1 = in_w - 1;
		}
		if (ix1 < ix0) {
			ix1 = ix0;
		}

		float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f, wsum = 0.0f;
		for (int ix = ix0; ix <= ix1; ++ix) {
			double lo = x0 > (double)ix ? x0 : (double)ix;
			double hi = x1 < (double)(ix + 1) ? x1 : (double)(ix + 1);
			float  w  = (float)(hi - lo);
			if (w <= 0.0f) {
				continue;
			}
			const uint8_t *p  = in_row + (size_t)ix * 4;
			float          pa = (float)p[3] * (1.0f / 255.0f) + alpha_eps;
			r += srgb[p[0]] * pa * w;
			g += srgb[p[1]] * pa * w;
			b += srgb[p[2]] * pa * w;
			a += pa * w;
			wsum += w;
		}

		float  inv = wsum > 0.0f ? 1.0f / wsum : 0.0f;
		float *dst = out_row + (size_t)ox * 4;
		dst[0]     = r * inv;
		dst[1]     = g * inv;
		dst[2]     = b * inv;
		dst[3]     = a * inv;
	}
}

static void resize_image_rgba(const uint8_t *in, int in_w, int in_h, uint8_t *out, int out_w, int out_h) {
	if (in == NULL || out == NULL || in_w <= 0 || in_h <= 0 || out_w <= 0 || out_h <= 0) {
		return;
	}
	if (in_w == out_w && in_h == out_h) {
		if (in != out) {
			memcpy(out, in, (size_t)in_w * (size_t)in_h * 4);
		}
		return;
	}

	float srgb[256];
	for (int i = 0; i < 256; ++i) {
		float f = (float)i * (1.0f / 255.0f);
		srgb[i] = f <= 0.04045f ? f / 12.92f : powf((f + 0.055f) / 1.055f, 2.4f);
	}

	size_t row_floats = (size_t)out_w * 4;
	float *buf        = (float *)malloc(row_floats * 3 * sizeof(float));
	if (buf == NULL) {
		return;
	}
	float *cache[2]   = {buf, buf + row_floats};
	float *acc        = buf + row_floats * 2;
	int    cache_y[2] = {-1, -1};

	for (int oy = 0; oy < out_h; ++oy) {
		double y0  = (double)oy * (double)in_h / (double)out_h;
		double y1  = (double)(oy + 1) * (double)in_h / (double)out_h;
		int    iy0 = (int)y0;
		int    iy1 = (int)ceil(y1) - 1;
		if (iy0 < 0) {
			iy0 = 0;
		}
		if (iy1 >= in_h) {
			iy1 = in_h - 1;
		}
		if (iy1 < iy0) {
			iy1 = iy0;
		}

		memset(acc, 0, row_floats * sizeof(float));
		float wsum = 0.0f;

		for (int iy = iy0; iy <= iy1; ++iy) {
			double lo = y0 > (double)iy ? y0 : (double)iy;
			double hi = y1 < (double)(iy + 1) ? y1 : (double)(iy + 1);
			float  w  = (float)(hi - lo);
			if (w <= 0.0f) {
				continue;
			}
			int slot = iy & 1;
			if (cache_y[slot] != iy) {
				resize_row_x(in + (size_t)iy * (size_t)in_w * 4, in_w, cache[slot], out_w, srgb);
				cache_y[slot] = iy;
			}
			const float *src = cache[slot];
			for (size_t i = 0; i < row_floats; ++i) {
				acc[i] += src[i] * w;
			}
			wsum += w;
		}

		float    inv     = wsum > 0.0f ? 1.0f / wsum : 0.0f;
		uint8_t *out_row = out + (size_t)oy * (size_t)out_w * 4;
		for (int ox = 0; ox < out_w; ++ox) {
			const float *p     = acc + (size_t)ox * 4;
			float        a     = p[3] * inv;
			float        inv_a = p[3] > 0.0f ? 1.0f / p[3] : 0.0f;
			uint8_t     *d     = out_row + (size_t)ox * 4;
			d[0]               = resize_linear_to_srgb(p[0] * inv_a);
			d[1]               = resize_linear_to_srgb(p[1] * inv_a);
			d[2]               = resize_linear_to_srgb(p[2] * inv_a);
			d[3]               = resize_float_to_u8(a);
		}
	}

	free(buf);
}

static void *scale_image(gpu_texture_t img, int width, int height) {
	unsigned char *scaled = malloc(width * height * 4);
	resize_image_rgba(img.data, img.width, img.height, scaled, width, height);
	return scaled;
}

// Courtesy of https://github.com/Kode/kraffiti

static void write_ico_header(FILE *file) {
	fputc(0, file);
	fputc(0, file);
	short type_ico = 1;
	fwrite(&type_ico, 1, 2, file);
	short img_count = 5;
	fwrite(&img_count, 1, 2, file);
}

static void write_ico_entry(FILE *file, int width, int height, int size, int offset) {
	fputc(width == 256 ? 0 : width, file);
	fputc(height == 256 ? 0 : height, file);
	fputc(0, file);
	fputc(0, file);
	short color_planes = 1;
	fwrite(&color_planes, 1, 2, file);
	short bpp = 32;
	fwrite(&bpp, 1, 2, file);
	fwrite(&size, 1, 4, file);
	fwrite(&offset, 1, 4, file);
}

void export_ico(const char *from, const char *to) {
	gpu_texture_t img = read_png_jpg(from);
	if (img.data == NULL) {
		return;
	}
	FILE *file = fopen(to, "wb");

	const int sizes[5] = {16, 24, 32, 48, 256};
	buffer_t *pngs[5];
	for (int i = 0; i < 5; ++i) {
		int            s    = sizes[i];
		unsigned char *data = scale_image(img, s, s);
		buffer_t       raw  = {.buffer = data, .length = (uint32_t)(s * s * 4), .capacity = (uint32_t)(s * s * 4)};
		pngs[i]             = iron_encode_png(&raw, s, s, 0);
		free(data);
	}

	write_ico_header(file);
	int ico_offset = 6 + 16 * 5;
	for (int i = 0; i < 5; ++i) {
		write_ico_entry(file, sizes[i], sizes[i], (int)pngs[i]->length, ico_offset);
		ico_offset += (int)pngs[i]->length;
	}
	for (int i = 0; i < 5; ++i) {
		fwrite(pngs[i]->buffer, 1, pngs[i]->length, file);
		free(pngs[i]->buffer);
		free(pngs[i]);
	}
	fclose(file);
	free(img.data);
}

void export_png(const char *from, const char *to, int width, int height) {
	gpu_texture_t img = read_png_jpg(from);
	if (img.data == NULL) {
		return;
	}

	if (width > 0 && height > 0) {
		unsigned char *scaled = scale_image(img, width, height);
		free(img.data);
		img.data = scaled;
	}
	else {
		width  = img.width;
		height = img.height;
	}

	buffer_t raw = {.buffer = (uint8_t *)img.data, .length = (uint32_t)(width * height * 4), .capacity = (uint32_t)(width * height * 4)};
	iron_write_png((char *)to, &raw, width, height, 0);
	free(img.data);
}

static void write_k(int width, int height, const char *format, char *data, int size, const char *filename) {
	FILE *file = fopen(filename, "wb");
	fputc((unsigned char)width, file);
	fputc((unsigned char)(width >> 8), file);
	fputc((unsigned char)(width >> 16), file);
	fputc((unsigned char)(width >> 24), file);
	fputc((unsigned char)height, file);
	fputc((unsigned char)(height >> 8), file);
	fputc((unsigned char)(height >> 16), file);
	fputc((unsigned char)(height >> 24), file);
	fputc(format[0], file);
	fputc(format[1], file);
	fputc(format[2], file);
	fputc(format[3], file);
	fputc((unsigned char)size, file);
	fputc((unsigned char)(size >> 8), file);
	fputc((unsigned char)(size >> 16), file);
	fputc((unsigned char)(size >> 24), file);
	fwrite(data, 1, size, file);
	fclose(file);
}

void export_k(const char *from, const char *to) {
	gpu_texture_t img;
	if (ends_with(from, ".hdr")) {
		img = read_hdr(from);
		// F32 to F16
		float    *f32_data = (float *)img.data;
		uint16_t *f16_data = (uint16_t *)img.data;
		for (int i = 0; i < img.width * img.height * 4; ++i) {
			f16_data[i] = float_to_half_fast(f32_data[i]);
		}
	}
	else {
		img = read_png_jpg(from);
	}

	// Single channel source, store one channel only (loaded as r8)
	// Gray+alpha source, store luminance and alpha only
	bool           is_r8   = !img.is_hdr && img.comp == 1;
	bool           is_gray = !img.is_hdr && img.comp == 2;
	unsigned char *rgba    = (unsigned char *)img.data;
	if (is_r8) {
		for (int i = 0; i < img.width * img.height; ++i) {
			rgba[i] = rgba[i * 4];
		}
	}
	else if (is_gray) {
		for (int i = 0; i < img.width * img.height; ++i) {
			rgba[i * 2]     = rgba[i * 4];
			rgba[i * 2 + 1] = rgba[i * 4 + 3];
		}
	}

	int       pixel_size = img.is_hdr ? 8 : is_r8 ? 1 : is_gray ? 2 : 4;
	uint32_t  raw_size   = (uint32_t)(img.width * img.height * pixel_size);
	buffer_t  raw        = {.buffer = (uint8_t *)img.data, .length = raw_size, .capacity = raw_size};
	buffer_t *compressed = lz4_encode_hc(&raw);
	write_k(img.width, img.height, img.is_hdr ? "LZ4F" : is_r8 ? "LZ4R" : is_gray ? "LZ4G" : "LZ4 ", (char *)compressed->buffer, (int)compressed->length, to);
	array_free(compressed);
	free(compressed);
	free(img.data);
}
