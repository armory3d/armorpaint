
#include "iron_image_write.h"
#include "iron_zip.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <wchar.h>
__declspec(dllimport) int __stdcall MultiByteToWideChar(unsigned int cp, unsigned long flags, const char *str, int cbmb, wchar_t *widestr, int cchwide);
#endif

typedef struct {
	uint8_t *data;
	int      len;
	int      cap;
} img_buf_t;

static void img_reserve(img_buf_t *b, int extra) {
	if (b->len + extra <= b->cap) {
		return;
	}
	int cap = b->cap > 0 ? b->cap : 4096;
	while (cap < b->len + extra) {
		cap *= 2;
	}
	b->data = (uint8_t *)realloc(b->data, (size_t)cap);
	b->cap  = cap;
}

static buffer_t *img_wrap(uint8_t *data, int len, int cap) {
	buffer_t *buf = (buffer_t *)malloc(sizeof(buffer_t));
	buf->buffer   = data;
	buf->length   = (uint32_t)len;
	buf->capacity = (uint32_t)cap;
	return buf;
}

static void img_save_free(const char *path, buffer_t *buf) {
	if (buf->buffer != NULL) {
#ifdef _WIN32
		wchar_t wpath[1024];
		FILE   *f = MultiByteToWideChar(65001, 0, path, -1, wpath, 1024) ? _wfopen(wpath, L"wb") : NULL;
#else
		FILE *f = fopen(path, "wb");
#endif
		if (f != NULL) {
			fwrite(buf->buffer, 1, buf->length, f);
			fclose(f);
		}
		free(buf->buffer);
	}
	free(buf);
}

// --- PNG ---

static void img_be32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint32_t img_crc32(const uint8_t *buf, int len) {
	static uint32_t t[4][256];
	if (t[0][255] == 0) {
		for (uint32_t i = 0; i < 256; ++i) {
			uint32_t c = i;
			for (int k = 0; k < 8; ++k) {
				c = (c & 1) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
			}
			t[0][i] = c;
		}
		for (int s = 1; s < 4; ++s) {
			for (int i = 0; i < 256; ++i) {
				t[s][i] = (t[s - 1][i] >> 8) ^ t[0][t[s - 1][i] & 0xff];
			}
		}
	}
	uint32_t c = ~0u;
	int      i = 0;
	for (; i + 4 <= len; i += 4) {
		uint32_t v;
		memcpy(&v, buf + i, 4);
		c ^= v;
		c = t[3][c & 0xff] ^ t[2][(c >> 8) & 0xff] ^ t[1][(c >> 16) & 0xff] ^ t[0][c >> 24];
	}
	for (; i < len; ++i) {
		c = t[0][(c ^ buf[i]) & 0xff] ^ (c >> 8);
	}
	return ~c;
}

static uint8_t *img_png_chunk(uint8_t *o, const char tag[4], const void *data, int len) {
	img_be32(o, (uint32_t)len);
	memcpy(o + 4, tag, 4);
	if (len > 0 && data != NULL) {
		memcpy(o + 8, data, (size_t)len);
	}
	img_be32(o + 8 + len, img_crc32(o + 4, len + 4));
	return o + 12 + len;
}

buffer_t *iron_encode_png(buffer_t *bytes, i32 w, i32 h, i32 format) {
	if (bytes == NULL || bytes->buffer == NULL || w <= 0 || h <= 0) {
		return img_wrap(NULL, 0, 0);
	}
	static const uint8_t ctype[5] = {0, 0, 4, 2, 6};
	static const uint8_t sig[8]   = {137, 80, 78, 71, 13, 10, 26, 10};

	int      comp     = format == 0 ? 4 : format == 2 ? 3 : 1;
	int      row_len  = w * comp;
	int      filt_len = (row_len + 1) * h;
	uint8_t *filt     = (uint8_t *)malloc((size_t)filt_len);
	uint8_t *src      = bytes->buffer;

	for (int y = 0; y < h; ++y) {
		uint8_t *dst = filt + (size_t)y * (row_len + 1);
		*dst++       = 1; // Sub filter
		if (format <= 1) {
			const uint8_t *row = src + (size_t)y * row_len;
			for (int i = 0; i < comp; ++i) {
				dst[i] = row[i];
			}
			for (int i = comp; i < row_len; ++i) {
				dst[i] = (uint8_t)(row[i] - row[i - comp]);
			}
		}
		else if (format == 2) {
			const uint8_t *row = src + (size_t)y * w * 4;
			dst[0]             = row[0];
			dst[1]             = row[1];
			dst[2]             = row[2];
			for (int x = 1; x < w; ++x) {
				dst[x * 3 + 0] = (uint8_t)(row[x * 4 + 0] - row[(x - 1) * 4 + 0]);
				dst[x * 3 + 1] = (uint8_t)(row[x * 4 + 1] - row[(x - 1) * 4 + 1]);
				dst[x * 3 + 2] = (uint8_t)(row[x * 4 + 2] - row[(x - 1) * 4 + 2]);
			}
		}
		else {
			const uint8_t *row = src + (size_t)y * w * 4 + (format - 3);
			dst[0]             = row[0];
			for (int x = 1; x < w; ++x) {
				dst[x] = (uint8_t)(row[x * 4] - row[(x - 1) * 4]);
			}
		}
	}

	int      zbound = iron_zip_bound(filt_len);
	uint8_t *out    = (uint8_t *)malloc((size_t)(8 + 25 + 12 + zbound + 12));
	uint8_t *o      = out;
	memcpy(o, sig, 8);
	o += 8;

	uint8_t ihdr[13] = {0};
	img_be32(ihdr, (uint32_t)w);
	img_be32(ihdr + 4, (uint32_t)h);
	ihdr[8] = 8;
	ihdr[9] = ctype[comp];
	o       = img_png_chunk(o, "IHDR", ihdr, 13);

	int zlen = iron_zip_zdeflate(o + 8, filt, filt_len);
	free(filt);
	o = img_png_chunk(o, "IDAT", NULL, zlen);
	o = img_png_chunk(o, "IEND", NULL, 0);

	int      total   = (int)(o - out);
	uint8_t *trimmed = (uint8_t *)realloc(out, (size_t)total);
	return img_wrap(trimmed != NULL ? trimmed : out, total, total);
}

void iron_write_png(char *path, buffer_t *bytes, i32 w, i32 h, i32 format) {
	img_save_free(path, iron_encode_png(bytes, w, h, format));
}

// --- JPEG ---

static const uint8_t jpg_zz[64] = {
    0,  1,  5,  6,  14, 15, 27, 28, 2,  4,  7,  13, 16, 26, 29, 42, 3,  8,  12, 17, 25, 30, 41, 43, 9,  11, 18, 24, 31, 40, 44, 53,
    10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38, 46, 51, 55, 60, 21, 34, 37, 47, 50, 56, 59, 61, 35, 36, 48, 49, 57, 58, 62, 63,
};

typedef struct {
	uint8_t *p;
	uint64_t buf;
	int      cnt;
} jpg_bw_t;

typedef struct {
	uint16_t code[256];
	uint8_t  len[256];
} jpg_huff_t;

static void jpg_build_huff(const uint8_t *bits, const uint8_t *vals, jpg_huff_t *ht) {
	uint16_t c = 0;
	for (int b = 1, k = 0; b <= 16; ++b) {
		for (int i = 0; i < bits[b - 1]; ++i) {
			uint8_t s   = vals[k++];
			ht->code[s] = c++;
			ht->len[s]  = (uint8_t)b;
		}
		c <<= 1;
	}
}

static inline void jpg_put(jpg_bw_t *bw, uint64_t code, int n) {
	bw->cnt += n;
	bw->buf = (bw->buf << n) | code;
	while (bw->cnt >= 8) {
		bw->cnt -= 8;
		uint8_t c = (uint8_t)(bw->buf >> bw->cnt);
		*bw->p++  = c;
		if (c == 0xff) {
			*bw->p++ = 0;
		}
	}
}

static inline int jpg_bitlen(int v) {
#if defined(__GNUC__) || defined(__clang__)
	return 32 - __builtin_clz((unsigned int)v);
#else
	int n = 1;
	while (v >>= 1) {
		++n;
	}
	return n;
#endif
}

static inline void jpg_dct1d(float *d0, float *d1, float *d2, float *d3, float *d4, float *d5, float *d6, float *d7) {
	float t0 = *d0 + *d7, t7 = *d0 - *d7, t1 = *d1 + *d6, t6 = *d1 - *d6;
	float t2 = *d2 + *d5, t5 = *d2 - *d5, t3 = *d3 + *d4, t4 = *d3 - *d4;
	float t10 = t0 + t3, t13 = t0 - t3, t11 = t1 + t2, t12 = t1 - t2;
	float z1 = (t12 + t13) * 0.707106781f;
	*d0      = t10 + t11;
	*d4      = t10 - t11;
	*d2      = t13 + z1;
	*d6      = t13 - z1;

	t10      = t4 + t5;
	t11      = t5 + t6;
	t12      = t6 + t7;
	float z5 = (t10 - t12) * 0.382683433f;
	float z2 = t10 * 0.541196100f + z5;
	float z4 = t12 * 1.306562965f + z5;
	float z3 = t11 * 0.707106781f;
	*d5      = t7 - z3 + z2;
	*d3      = t7 - z3 - z2;
	*d1      = t7 + z3 + z4;
	*d7      = t7 + z3 - z4;
}

static int jpg_encode_du(jpg_bw_t *bw, float cdu[64], const float *fdtbl, int dc, const jpg_huff_t *ht_dc, const jpg_huff_t *ht_ac) {
	for (int y = 0; y < 64; y += 8) {
		jpg_dct1d(cdu + y, cdu + y + 1, cdu + y + 2, cdu + y + 3, cdu + y + 4, cdu + y + 5, cdu + y + 6, cdu + y + 7);
	}
	for (int x = 0; x < 8; ++x) {
		jpg_dct1d(cdu + x, cdu + x + 8, cdu + x + 16, cdu + x + 24, cdu + x + 32, cdu + x + 40, cdu + x + 48, cdu + x + 56);
	}

	int du[64];
	for (int i = 0; i < 64; ++i) {
		du[jpg_zz[i]] = (int)(cdu[i] * fdtbl[i] + 16384.5f) - 16384;
	}

	int diff = du[0] - dc;
	if (diff == 0) {
		jpg_put(bw, ht_dc->code[0], ht_dc->len[0]);
	}
	else {
		int      b    = jpg_bitlen(diff < 0 ? -diff : diff);
		uint32_t bits = (uint32_t)(diff < 0 ? diff - 1 : diff) & ((1u << b) - 1u);
		jpg_put(bw, ((uint64_t)ht_dc->code[b] << b) | bits, ht_dc->len[b] + b);
	}

	int end0 = 63;
	while (end0 > 0 && du[end0] == 0) {
		--end0;
	}
	if (end0 == 0) {
		jpg_put(bw, ht_ac->code[0], ht_ac->len[0]);
		return du[0];
	}

	for (int i = 1; i <= end0; ++i) {
		int start = i;
		while (i <= end0 && du[i] == 0) {
			++i;
		}
		int z = i - start;
		while (z >= 16) {
			jpg_put(bw, ht_ac->code[0xf0], ht_ac->len[0xf0]);
			z -= 16;
		}
		int      v    = du[i];
		int      b    = jpg_bitlen(v < 0 ? -v : v);
		int      sym  = (z << 4) | b;
		uint32_t bits = (uint32_t)(v < 0 ? v - 1 : v) & ((1u << b) - 1u);
		jpg_put(bw, ((uint64_t)ht_ac->code[sym] << b) | bits, ht_ac->len[sym] + b);
	}
	if (end0 != 63) {
		jpg_put(bw, ht_ac->code[0], ht_ac->len[0]);
	}
	return du[0];
}

buffer_t *iron_encode_jpg(buffer_t *bytes, i32 w, i32 h, i32 format, i32 quality) {
	if (bytes == NULL || bytes->buffer == NULL || w <= 0 || h <= 0) {
		return img_wrap(NULL, 0, 0);
	}

	static const uint8_t yqt[64] = {
	    16, 11, 10, 16, 24, 40,  51,  61, 12, 12, 14, 19, 26, 58,  60,  55, 14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
	    18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99,
	};
	static const uint8_t uvqt[64] = {
	    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
	    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
	};
	static const float   aasf[8]        = {2.828427125f, 3.923141227f, 3.695518130f, 3.325878449f, 2.828427125f, 2.222280940f, 1.530733729f, 0.780361288f};
	static const uint8_t dc_y_bits[16]  = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
	static const uint8_t dc_uv_bits[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
	static const uint8_t dc_vals[12]    = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
	static const uint8_t ac_y_bits[16]  = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
	static const uint8_t ac_y_vals[162] = {
	    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
	    0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
	    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
	    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
	    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
	    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
	    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
	};
	static const uint8_t ac_uv_bits[16]  = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
	static const uint8_t ac_uv_vals[162] = {
	    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
	    0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
	    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
	    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
	    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
	    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
	    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
	};

	const struct {
		uint8_t        id;
		const uint8_t *bits;
		const uint8_t *vals;
		int            nvals;
	} dht[4] = {
	    {0x00, dc_y_bits, dc_vals, 12},
	    {0x10, ac_y_bits, ac_y_vals, 162},
	    {0x01, dc_uv_bits, dc_vals, 12},
	    {0x11, ac_uv_bits, ac_uv_vals, 162},
	};
	jpg_huff_t ht[4];
	for (int i = 0; i < 4; ++i) {
		jpg_build_huff(dht[i].bits, dht[i].vals, &ht[i]);
	}

	quality       = quality ? quality : 90;
	int subsample = quality <= 90 ? 1 : 0;
	quality       = quality < 1 ? 1 : quality > 100 ? 100 : quality;
	int qscale    = quality < 50 ? 5000 / quality : 200 - quality * 2;

	uint8_t ytbl[64], uvtbl[64];
	float   fdtbl_y[64], fdtbl_uv[64];
	for (int i = 0; i < 64; ++i) {
		int yv           = (yqt[i] * qscale + 50) / 100;
		int uv           = (uvqt[i] * qscale + 50) / 100;
		ytbl[jpg_zz[i]]  = (uint8_t)(yv < 1 ? 1 : yv > 255 ? 255 : yv);
		uvtbl[jpg_zz[i]] = (uint8_t)(uv < 1 ? 1 : uv > 255 ? 255 : uv);
	}
	for (int r = 0, k = 0; r < 8; ++r) {
		for (int c = 0; c < 8; ++c, ++k) {
			float s     = aasf[r] * aasf[c];
			fdtbl_y[k]  = 1.0f / (ytbl[jpg_zz[k]] * s);
			fdtbl_uv[k] = 1.0f / (uvtbl[jpg_zz[k]] * s);
		}
	}

	img_buf_t out = {0};
	img_reserve(&out, (w * h) / 2 + 4096);

	static const uint8_t head0[] = {0xff, 0xd8, 0xff, 0xe0, 0, 0x10, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 0xff, 0xdb, 0, 0x84, 0};
	static const uint8_t head2[] = {0xff, 0xda, 0, 0x0c, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 0x3f, 0};
	uint8_t              head1[] = {0xff,       0xc0,
	                                0,          0x11,
	                                8,          (uint8_t)(h >> 8),
	                                (uint8_t)h, (uint8_t)(w >> 8),
	                                (uint8_t)w, 3,
	                                1,          (uint8_t)(subsample ? 0x22 : 0x11),
	                                0,          2,
	                                0x11,       1,
	                                3,          0x11,
	                                1,          0xff,
	                                0xc4,       0x01,
	                                0xa2};
	uint8_t             *o       = out.data;
	memcpy(o, head0, sizeof(head0));
	o += sizeof(head0);
	memcpy(o, ytbl, 64);
	o += 64;
	*o++ = 1;
	memcpy(o, uvtbl, 64);
	o += 64;
	memcpy(o, head1, sizeof(head1));
	o += sizeof(head1);
	for (int i = 0; i < 4; ++i) {
		*o++ = dht[i].id;
		memcpy(o, dht[i].bits, 16);
		o += 16;
		memcpy(o, dht[i].vals, (size_t)dht[i].nvals);
		o += dht[i].nvals;
	}
	memcpy(o, head2, sizeof(head2));
	o += sizeof(head2);

	int            step    = format == 1 ? 1 : 4;
	int            is_gray = format == 1 || format > 2;
	const uint8_t *src     = bytes->buffer + (format > 2 ? format - 3 : 0);
	int            dcy = 0, dcu = 0, dcv = 0;
	int            mcu = subsample ? 16 : 8;
	jpg_bw_t       bw  = {.p = o, .buf = 0, .cnt = 0};

	for (int y = 0; y < h; y += mcu) {
		const uint8_t *rows[16];
		for (int r = 0; r < mcu; ++r) {
			rows[r] = src + (size_t)(y + r < h ? y + r : h - 1) * w * step;
		}
		for (int x = 0; x < w; x += mcu) {
			out.len = (int)(bw.p - out.data);
			img_reserve(&out, 3072);
			bw.p = out.data + out.len;

			float Y[4][64], U[64], V[64];
			int   cols[16];
			for (int c = 0; c < mcu; ++c) {
				cols[c] = (x + c < w ? x + c : w - 1) * step;
			}

			if (subsample) {
				for (int by = 0; by < 8; ++by) {
					const uint8_t *r0 = rows[by * 2], *r1 = rows[by * 2 + 1];
					int            qy = (by >> 2) * 2, ry = (by & 3) * 16;
					for (int bx = 0; bx < 8; ++bx) {
						int            c0 = cols[bx * 2], c1 = cols[bx * 2 + 1];
						const uint8_t *p00 = r0 + c0, *p01 = r0 + c1, *p10 = r1 + c0, *p11 = r1 + c1;
						float         *yb = Y[qy + (bx >> 2)] + ry + (bx & 3) * 2;
						if (is_gray) {
							yb[0] = (float)p00[0] - 128.0f;
							yb[1] = (float)p01[0] - 128.0f;
							yb[8] = (float)p10[0] - 128.0f;
							yb[9] = (float)p11[0] - 128.0f;
						}
						else {
							yb[0]          = 0.29900f * p00[0] + 0.58700f * p00[1] + 0.11400f * p00[2] - 128.0f;
							yb[1]          = 0.29900f * p01[0] + 0.58700f * p01[1] + 0.11400f * p01[2] - 128.0f;
							yb[8]          = 0.29900f * p10[0] + 0.58700f * p10[1] + 0.11400f * p10[2] - 128.0f;
							yb[9]          = 0.29900f * p11[0] + 0.58700f * p11[1] + 0.11400f * p11[2] - 128.0f;
							float rs       = (float)(p00[0] + p01[0] + p10[0] + p11[0]);
							float gs       = (float)(p00[1] + p01[1] + p10[1] + p11[1]);
							float bs       = (float)(p00[2] + p01[2] + p10[2] + p11[2]);
							U[by * 8 + bx] = (-0.16874f * rs - 0.33126f * gs + 0.50000f * bs) * 0.25f;
							V[by * 8 + bx] = (0.50000f * rs - 0.41869f * gs - 0.08131f * bs) * 0.25f;
						}
					}
				}
				for (int q = 0; q < 4; ++q) {
					dcy = jpg_encode_du(&bw, Y[q], fdtbl_y, dcy, &ht[0], &ht[1]);
				}
			}
			else {
				for (int r = 0; r < 8; ++r) {
					const uint8_t *row = rows[r];
					for (int c = 0; c < 8; ++c) {
						const uint8_t *p = row + cols[c];
						int            i = r * 8 + c;
						if (is_gray) {
							Y[0][i] = (float)p[0] - 128.0f;
						}
						else {
							float R = p[0], G = p[1], B = p[2];
							Y[0][i] = 0.29900f * R + 0.58700f * G + 0.11400f * B - 128.0f;
							U[i]    = -0.16874f * R - 0.33126f * G + 0.50000f * B;
							V[i]    = 0.50000f * R - 0.41869f * G - 0.08131f * B;
						}
					}
				}
				dcy = jpg_encode_du(&bw, Y[0], fdtbl_y, dcy, &ht[0], &ht[1]);
			}

			if (is_gray) {
				uint64_t zc = ((uint64_t)ht[2].code[0] << ht[3].len[0]) | ht[3].code[0];
				int      zn = ht[2].len[0] + ht[3].len[0];
				jpg_put(&bw, zc, zn);
				jpg_put(&bw, zc, zn);
			}
			else {
				dcu = jpg_encode_du(&bw, U, fdtbl_uv, dcu, &ht[2], &ht[3]);
				dcv = jpg_encode_du(&bw, V, fdtbl_uv, dcv, &ht[2], &ht[3]);
			}
		}
	}

	out.len = (int)(bw.p - out.data);
	img_reserve(&out, 8);
	bw.p = out.data + out.len;
	jpg_put(&bw, 0x7f, 7);
	*bw.p++ = 0xff;
	*bw.p++ = 0xd9;
	out.len = (int)(bw.p - out.data);
	return img_wrap(out.data, out.len, out.cap);
}

void iron_write_jpg(char *path, buffer_t *bytes, i32 w, i32 h, i32 format, i32 quality) {
	img_save_free(path, iron_encode_jpg(bytes, w, h, format, quality));
}

// --- HDR ---

static inline void hdr_to_rgbe(float r, float g, float b, uint8_t *rgbe) {
	r       = r > 0.0f ? r : 0.0f;
	g       = g > 0.0f ? g : 0.0f;
	b       = b > 0.0f ? b : 0.0f;
	float v = r > g ? (r > b ? r : b) : (g > b ? g : b);
	if (v < 1e-32f) {
		rgbe[0] = rgbe[1] = rgbe[2] = rgbe[3] = 0;
		return;
	}
	uint32_t u;
	memcpy(&u, &v, 4);
	int e = (int)((u >> 23) & 0xff) - 126;
	if (e > 127) {
		e = 127;
	}
	uint32_t su = (uint32_t)(135 - e) << 23;
	float    s;
	memcpy(&s, &su, 4);
	rgbe[0] = (uint8_t)(r * s);
	rgbe[1] = (uint8_t)(g * s);
	rgbe[2] = (uint8_t)(b * s);
	rgbe[3] = (uint8_t)(e + 128);
}

buffer_t *iron_encode_hdr(buffer_t *bytes, i32 w, i32 h) {
	if (bytes == NULL || bytes->buffer == NULL || w <= 0 || h <= 0) {
		return img_wrap(NULL, 0, 0);
	}

	img_buf_t out = {0};
	img_reserve(&out, w * h * 4 + 256);
	out.len = snprintf((char *)out.data, 128, "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %d +X %d\n", h, w);

	uint8_t *scan = (uint8_t *)malloc((size_t)w * 4);
	for (int y = 0; y < h; ++y) {
		img_reserve(&out, w * 5 + 8);
		uint8_t *o = out.data + out.len;

		if (w < 8 || w >= 32768) {
			for (int x = 0; x < w; ++x) {
				uint32_t p = (uint32_t)(y * w + x) * 8;
				hdr_to_rgbe(buffer_get_f16(bytes, p), buffer_get_f16(bytes, p + 2), buffer_get_f16(bytes, p + 4), o);
				o += 4;
			}
		}
		else {
			for (int x = 0; x < w; ++x) {
				uint32_t p = (uint32_t)(y * w + x) * 8;
				uint8_t  rgbe[4];
				hdr_to_rgbe(buffer_get_f16(bytes, p), buffer_get_f16(bytes, p + 2), buffer_get_f16(bytes, p + 4), rgbe);
				scan[x]         = rgbe[0];
				scan[x + w]     = rgbe[1];
				scan[x + w * 2] = rgbe[2];
				scan[x + w * 3] = rgbe[3];
			}
			*o++ = 2;
			*o++ = 2;
			*o++ = (uint8_t)(w >> 8);
			*o++ = (uint8_t)w;

			for (int c = 0; c < 4; ++c) {
				const uint8_t *comp = scan + (size_t)c * w;
				for (int x = 0; x < w;) {
					int r = x;
					while (r + 2 < w && !(comp[r] == comp[r + 1] && comp[r] == comp[r + 2])) {
						++r;
					}
					if (r + 2 >= w) {
						r = w;
					}
					while (x < r) {
						int n = r - x > 128 ? 128 : r - x;
						*o++  = (uint8_t)n;
						memcpy(o, comp + x, (size_t)n);
						o += n;
						x += n;
					}
					if (r + 2 < w) {
						uint8_t v = comp[x];
						while (r < w && comp[r] == v) {
							++r;
						}
						while (x < r) {
							int n = r - x > 127 ? 127 : r - x;
							*o++  = (uint8_t)(n + 128);
							*o++  = v;
							x += n;
						}
					}
				}
			}
		}
		out.len = (int)(o - out.data);
	}
	free(scan);
	return img_wrap(out.data, out.len, out.cap);
}
