
#include "iron_image.h"
#include "iron_zip.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#define IMG_SSE2 1
#include <emmintrin.h>
#endif

static inline uint16_t img_u16le(const uint8_t *p) {
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t img_u32le(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint16_t img_u16be(const uint8_t *p) {
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static inline uint32_t img_u32be(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline uint64_t img_u64be(const uint8_t *p) {
	return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) | ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) | ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
	       ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}
static inline uint8_t img_clamp8(int v) {
	return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}
static inline bool img_check_dims(int w, int h, int bpp) {
	return w > 0 && h > 0 && w <= (1 << 24) && h <= (1 << 24) && (uint64_t)w * (uint64_t)h * (uint64_t)bpp <= (1ull << 30);
}
static inline void img_set_meta(int w, int h, int c, int *ow, int *oh, int *oc) {
	if (ow) {
		*ow = w;
	}
	if (oh) {
		*oh = h;
	}
	if (oc) {
		*oc = c;
	}
}

// --- PNG ---

static inline uint8_t png_paeth(int a, int b, int c) {
	int pa = b - c, pb = a - c, pc = pa + pb;
	pa = pa < 0 ? -pa : pa;
	pb = pb < 0 ? -pb : pb;
	pc = pc < 0 ? -pc : pc;
	return (pa <= pb && pa <= pc) ? (uint8_t)a : (pb <= pc ? (uint8_t)b : (uint8_t)c);
}

static bool png_unfilter_row(uint8_t *restrict dst, const uint8_t *restrict src, const uint8_t *restrict prev, int stride, int bpp, int filter) {
	if (filter == 0) {
		memcpy(dst, src, (size_t)stride);
	}
	else if (filter == 1) {
		for (int i = 0; i < bpp; ++i) {
			dst[i] = src[i];
		}
		for (int i = bpp; i < stride; ++i) {
			dst[i] = (uint8_t)(src[i] + dst[i - bpp]);
		}
	}
	else if (filter == 2) {
		for (int i = 0; i < stride; ++i) {
			dst[i] = (uint8_t)(src[i] + prev[i]);
		}
	}
	else if (filter == 3) {
		for (int i = 0; i < bpp; ++i) {
			dst[i] = (uint8_t)(src[i] + (prev[i] >> 1));
		}
		for (int i = bpp; i < stride; ++i) {
			dst[i] = (uint8_t)(src[i] + ((dst[i - bpp] + prev[i]) >> 1));
		}
	}
	else if (filter == 4) {
		for (int i = 0; i < bpp; ++i) {
			dst[i] = (uint8_t)(src[i] + prev[i]);
		}
		if (bpp == 4) {
			for (int i = 4; i < stride; ++i) {
				dst[i] = (uint8_t)(src[i] + png_paeth(dst[i - 4], prev[i], prev[i - 4]));
			}
		}
		else if (bpp == 3) {
			for (int i = 3; i < stride; ++i) {
				dst[i] = (uint8_t)(src[i] + png_paeth(dst[i - 3], prev[i], prev[i - 3]));
			}
		}
		else {
			for (int i = bpp; i < stride; ++i) {
				dst[i] = (uint8_t)(src[i] + png_paeth(dst[i - bpp], prev[i], prev[i - bpp]));
			}
		}
	}
	else {
		return false;
	}
	return true;
}

static void png_row_to_rgba(uint8_t *restrict dst, const uint8_t *restrict src, int w, int dx, int color, int depth, const uint8_t pal[256 * 4], bool has_trns,
                            const uint16_t trns[3]) {
	int step = dx * 4;
	if (depth == 8) {
		if (color == 6) {
			if (dx == 1) {
				memcpy(dst, src, (size_t)w * 4);
			}
			else {
				for (int x = 0; x < w; ++x, dst += step, src += 4) {
					memcpy(dst, src, 4);
				}
			}
		}
		else if (color == 2) {
			for (int x = 0; x < w; ++x, dst += step, src += 3) {
				dst[0] = src[0];
				dst[1] = src[1];
				dst[2] = src[2];
				dst[3] = (has_trns && src[0] == trns[0] && src[1] == trns[1] && src[2] == trns[2]) ? 0 : 255;
			}
		}
		else if (color == 3) {
			for (int x = 0; x < w; ++x, dst += step) {
				memcpy(dst, pal + src[x] * 4, 4);
			}
		}
		else if (color == 4) {
			for (int x = 0; x < w; ++x, dst += step, src += 2) {
				dst[0] = dst[1] = dst[2] = src[0];
				dst[3]                   = src[1];
			}
		}
		else {
			for (int x = 0; x < w; ++x, dst += step) {
				dst[0] = dst[1] = dst[2] = src[x];
				dst[3]                   = (has_trns && src[x] == trns[0]) ? 0 : 255;
			}
		}
	}
	else if (depth == 16) {
		for (int x = 0; x < w; ++x, dst += step) {
			if (color == 0) {
				dst[0] = dst[1] = dst[2] = src[0];
				dst[3]                   = (has_trns && img_u16be(src) == trns[0]) ? 0 : 255;
				src += 2;
			}
			else if (color == 2) {
				dst[0] = src[0];
				dst[1] = src[2];
				dst[2] = src[4];
				dst[3] = (has_trns && img_u16be(src) == trns[0] && img_u16be(src + 2) == trns[1] && img_u16be(src + 4) == trns[2]) ? 0 : 255;
				src += 6;
			}
			else if (color == 4) {
				dst[0] = dst[1] = dst[2] = src[0];
				dst[3]                   = src[2];
				src += 4;
			}
			else {
				dst[0] = src[0];
				dst[1] = src[2];
				dst[2] = src[4];
				dst[3] = src[6];
				src += 8;
			}
		}
	}
	else {
		static const uint8_t scale[5] = {0, 255, 85, 0, 17};
		int                  mask = (1 << depth) - 1, bitpos = 8;
		uint8_t              cur = 0;
		for (int x = 0; x < w; ++x, dst += step) {
			if (bitpos == 8) {
				cur    = *src++;
				bitpos = 0;
			}
			int idx = (cur >> (8 - depth - bitpos)) & mask;
			bitpos += depth;
			if (color == 3) {
				memcpy(dst, pal + idx * 4, 4);
			}
			else {
				dst[0] = dst[1] = dst[2] = (uint8_t)(idx * scale[depth]);
				dst[3]                   = (has_trns && idx == trns[0]) ? 0 : 255;
			}
		}
	}
}

static bool png_parse(const uint8_t *data, int len, bool info_only, uint8_t **out_px, int *out_w, int *out_h, int *out_comp) {
	static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
	if (len < 33 || memcmp(data, sig, 8) != 0) {
		return false;
	}

	int            w = 0, h = 0, depth = 0, color = 0, interlace = 0, idat_single_len = 0, idat_len = 0, idat_cap = 0;
	bool           has_ihdr = false, has_plte = false, has_trns = false;
	uint8_t        pal[256 * 4];
	uint16_t       trns[3]     = {0, 0, 0};
	const uint8_t *idat_single = NULL;
	uint8_t       *idat_buf    = NULL;
	memset(pal, 255, sizeof(pal));

	int pos = 8;
	while (pos + 12 <= len) {
		uint32_t clen = img_u32be(data + pos), tag = img_u32be(data + pos + 4);
		pos += 8;
		if ((uint64_t)pos + clen + 4 > (uint64_t)len) {
			break;
		}
		const uint8_t *cd = data + pos;
		pos += (int)clen + 4;

		if (tag == 0x49484452u) { // IHDR
			if (has_ihdr || clen != 13) {
				goto fail;
			}
			w         = (int)img_u32be(cd);
			h         = (int)img_u32be(cd + 4);
			depth     = cd[8];
			color     = cd[9];
			interlace = cd[12];
			if (cd[10] || cd[11] || interlace > 1 || (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16) ||
			    (color != 0 && color != 2 && color != 3 && color != 4 && color != 6) || ((color == 2 || color == 4 || color == 6) && depth < 8) ||
			    (color == 3 && depth == 16) || !img_check_dims(w, h, 4)) {
				goto fail;
			}
			has_ihdr = true;
		}
		else if (tag == 0x504c5445u) { // PLTE
			if (!has_ihdr || clen % 3 != 0 || clen > 768) {
				goto fail;
			}
			for (uint32_t i = 0; i < clen / 3; ++i) {
				pal[i * 4 + 0] = cd[i * 3 + 0];
				pal[i * 4 + 1] = cd[i * 3 + 1];
				pal[i * 4 + 2] = cd[i * 3 + 2];
				pal[i * 4 + 3] = 255;
			}
			has_plte = true;
		}
		else if (tag == 0x74524e53u) { // tRNS
			if (!has_ihdr) {
				goto fail;
			}
			if (color == 3 && has_plte && clen <= 256) {
				for (uint32_t i = 0; i < clen; ++i) {
					pal[i * 4 + 3] = cd[i];
				}
			}
			else if (color == 0 && clen == 2) {
				trns[0] = img_u16be(cd);
			}
			else if (color == 2 && clen == 6) {
				trns[0] = img_u16be(cd);
				trns[1] = img_u16be(cd + 2);
				trns[2] = img_u16be(cd + 4);
			}
			else {
				goto fail;
			}
			has_trns = true;
		}
		else if (tag == 0x49444154u) { // IDAT
			if (!has_ihdr || (color == 3 && !has_plte)) {
				goto fail;
			}
			if (info_only) {
				break;
			}
			if (clen == 0) {
				continue;
			}
			if (!idat_single && !idat_buf) {
				idat_single     = cd;
				idat_single_len = (int)clen;
			}
			else {
				int need = (idat_buf ? idat_len : idat_single_len) + (int)clen;
				if (need > idat_cap) {
					int cap = idat_cap ? idat_cap : 4096;
					while (cap < need) {
						cap *= 2;
					}
					uint8_t *nb = (uint8_t *)realloc(idat_buf, (size_t)cap);
					if (!nb) {
						goto fail;
					}
					if (!idat_buf && idat_single) {
						memcpy(nb, idat_single, (size_t)idat_single_len);
						idat_len = idat_single_len;
					}
					idat_buf = nb;
					idat_cap = cap;
				}
				memcpy(idat_buf + idat_len, cd, clen);
				idat_len += (int)clen;
			}
		}
		else if (tag == 0x49454e44u) {
			break;
		}
	}

	if (!has_ihdr) {
		goto fail;
	}
	int comp = color == 3 ? (has_trns ? 4 : 3) : ((color & 2 ? 3 : 1) + (color & 4 ? 1 : 0) + (has_trns ? 1 : 0));
	img_set_meta(w, h, comp, out_w, out_h, out_comp);
	if (info_only) {
		return true;
	}

	const uint8_t *zsrc = idat_buf ? idat_buf : idat_single;
	int            zlen = idat_buf ? idat_len : idat_single_len;
	if (!zsrc || zlen < 6 || (zsrc[0] & 0x0f) != 8 || ((zsrc[0] * 256 + zsrc[1]) % 31) != 0 || (zsrc[1] & 0x20) != 0) {
		goto fail;
	}

	static const int a7_x0[7] = {0, 4, 0, 2, 0, 1, 0}, a7_y0[7] = {0, 0, 4, 0, 2, 0, 1};
	static const int a7_dx[7] = {8, 8, 4, 4, 2, 2, 1}, a7_dy[7] = {8, 8, 8, 4, 4, 2, 2};
	int              ch = color == 3 ? 1 : ((color & 2 ? 3 : 1) + (color & 4 ? 1 : 0)), bpp = (ch * depth + 7) >> 3;
	uint64_t         raw_size = 0;
	int              npasses  = interlace ? 7 : 1;
	for (int p = 0; p < npasses; ++p) {
		int pw = interlace ? (w - a7_x0[p] + a7_dx[p] - 1) / a7_dx[p] : w;
		int ph = interlace ? (h - a7_y0[p] + a7_dy[p] - 1) / a7_dy[p] : h;
		if (pw > 0 && ph > 0) {
			raw_size += ((((uint64_t)pw * ch * depth + 7) >> 3) + 1) * (uint64_t)ph;
		}
	}
	if (raw_size > (1ull << 30)) {
		goto fail;
	}

	uint8_t *raw = (uint8_t *)malloc((size_t)raw_size + 300);
	if (!raw) {
		goto fail;
	}
	int inflated = iron_zip_inflate(raw, (int)raw_size + 300, zsrc + 2, zlen - 2);
	free(idat_buf);
	idat_buf = NULL;
	if (inflated < (int)raw_size) {
		free(raw);
		return false;
	}

	uint8_t *out        = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
	int      max_stride = (int)(((uint64_t)w * ch * depth + 7) >> 3);
	uint8_t *rows       = (uint8_t *)calloc(2, (size_t)max_stride);
	if (!out || !rows) {
		free(rows);
		free(raw);
		free(out);
		return false;
	}

	const uint8_t *sp = raw;
	if (!interlace && color == 6 && depth == 8) {
		int stride = w * 4;
		for (int y = 0; y < h; ++y, sp += stride + 1) {
			uint8_t *dst = out + (size_t)y * (size_t)stride;
			if (!png_unfilter_row(dst, sp + 1, y > 0 ? dst - stride : rows, stride, 4, sp[0])) {
				free(rows);
				free(raw);
				free(out);
				return false;
			}
		}
	}
	else {
		for (int p = 0; p < npasses; ++p) {
			int x0 = interlace ? a7_x0[p] : 0, y0 = interlace ? a7_y0[p] : 0;
			int dx = interlace ? a7_dx[p] : 1, dy = interlace ? a7_dy[p] : 1;
			int pw = (w - x0 + dx - 1) / dx, ph = (h - y0 + dy - 1) / dy;
			if (pw <= 0 || ph <= 0) {
				continue;
			}
			int stride = (int)(((uint64_t)pw * ch * depth + 7) >> 3);
			memset(rows + max_stride, 0, (size_t)stride);
			for (int y = 0; y < ph; ++y, sp += stride + 1) {
				uint8_t *cur  = rows + (size_t)(y & 1) * (size_t)max_stride;
				uint8_t *prev = rows + (size_t)((y ^ 1) & 1) * (size_t)max_stride;
				if (!png_unfilter_row(cur, sp + 1, prev, stride, bpp, sp[0])) {
					free(rows);
					free(raw);
					free(out);
					return false;
				}
				png_row_to_rgba(out + ((size_t)(y0 + y * dy) * (size_t)w + (size_t)x0) * 4, cur, pw, dx, color, depth, pal, has_trns, trns);
			}
		}
	}

	free(rows);
	free(raw);
	*out_px = out;
	return true;
fail:
	free(idat_buf);
	return false;
}

// --- JPEG ---

#define JPG_FAST_BITS 9
#define JPG_FAST_SIZE (1 << JPG_FAST_BITS)

static const uint8_t jpg_unzig_t[64] = {
    0,  8,  1,  2, 9,  16, 24, 17, 10, 3,  4,  11, 18, 25, 32, 40, 33, 26, 19, 12, 5,  6,  13, 20, 27, 34, 41, 48, 56, 49, 42, 35,
    28, 21, 14, 7, 15, 22, 29, 36, 43, 50, 57, 58, 51, 44, 37, 30, 23, 31, 38, 45, 52, 59, 60, 53, 46, 39, 47, 54, 61, 62, 55, 63,
};

typedef struct {
	uint16_t fast[JPG_FAST_SIZE];
	int16_t  fast_ac[JPG_FAST_SIZE];
	uint32_t maxcode[18];
	int      delta[17], num_vals;
	uint8_t  vals[256];
	bool     valid;
} jpg_huff_t;

typedef struct {
	int      id, hs, vs, tq, dc_pred, td, ta, w, h, stride, cw, ch;
	uint8_t *plane, *strip, *prev_row;
	int16_t *coeff;
} jpg_comp_t;

typedef struct {
	const uint8_t *ip, *ie;
	uint64_t       bb;
	int            bc, w, h, ncomp, max_h, max_v, mcu_w, mcu_h;
	int            restart_interval, todo, eob_run, app14_transform;
	int            spec_start, spec_end, succ_high, succ_low, scan_n, order[4];
	uint8_t        marker;
	bool           nomore, progressive, jfif, rgb_ids, dq_valid[4];
	jpg_comp_t     comp[4];
	uint16_t       dq[4][64];
	jpg_huff_t     huff_dc[4], huff_ac[4];
} jpg_t;

static bool jpg_build_huff(jpg_huff_t *h, const uint8_t counts[16], const uint8_t *vals, bool is_ac) {
	memset(h->fast, 0, sizeof(h->fast));
	if (is_ac) {
		memset(h->fast_ac, 0, sizeof(h->fast_ac));
	}
	int total = 0;
	for (int i = 0; i < 16; ++i) {
		total += counts[i];
	}
	if (total > 256) {
		return false;
	}
	memcpy(h->vals, vals, (size_t)total);
	h->num_vals = total;

	uint32_t code = 0;
	int      k    = 0;
	for (int len = 1; len <= 16; ++len) {
		h->delta[len] = k - (int)code;
		for (int i = 0; i < counts[len - 1]; ++i) {
			uint8_t sym = vals[k++];
			if (len <= JPG_FAST_BITS) {
				uint32_t idx = code << (JPG_FAST_BITS - len), cnt = 1u << (JPG_FAST_BITS - len);
				uint16_t ent = (uint16_t)((len << 8) | sym);
				for (uint32_t c = 0; c < cnt; ++c) {
					h->fast[idx + c] = ent;
				}
				int run = sym >> 4, s = sym & 15;
				if (is_ac && s >= 1 && s <= 7 && len + s <= JPG_FAST_BITS) {
					int      rem = JPG_FAST_BITS - len - s, half = 1 << (s - 1), neg = -(1 << s) + 1;
					uint32_t rcnt = 1u << rem;
					for (int m = 0; m < (1 << s); ++m) {
						int      mag  = m < half ? (m + neg) : m;
						int16_t  aent = (int16_t)(((uint16_t)(uint8_t)mag << 8) | (run << 4) | (len + s));
						uint32_t aidx = ((code << s) | (uint32_t)m) << rem;
						for (uint32_t c = 0; c < rcnt; ++c) {
							h->fast_ac[aidx + c] = aent;
						}
					}
				}
			}
			++code;
		}
		h->maxcode[len] = code << (16 - len);
		code <<= 1;
	}
	h->maxcode[17] = 0xffffffffu;
	h->valid       = true;
	return true;
}

static void jpg_refill_slow(jpg_t *j) {
	while (j->bc <= 56) {
		if (j->nomore || j->ip >= j->ie) {
			j->bc = 64;
			return;
		}
		uint8_t b = *j->ip++;
		if (b == 0xff) {
			while (j->ip < j->ie && *j->ip == 0xff) {
				++j->ip;
			}
			if (j->ip >= j->ie || *j->ip != 0) {
				j->marker = j->ip < j->ie ? *j->ip++ : 0;
				j->nomore = true;
				j->bc     = 64;
				return;
			}
			++j->ip;
		}
		j->bc += 8;
		j->bb |= (uint64_t)b << (64 - j->bc);
	}
}

static inline void jpg_refill(jpg_t *j) {
	if (!j->nomore && j->ip + 8 <= j->ie) {
		uint64_t w = img_u64be(j->ip), t = ~w;
		if (((t - 0x0101010101010101ull) & ~t & 0x8080808080808080ull) == 0) {
			int nb = (63 - j->bc) >> 3;
			j->bb |= (w & (~0ull << (64 - nb * 8))) >> j->bc;
			j->ip += nb;
			j->bc += nb * 8;
			return;
		}
	}
	jpg_refill_slow(j);
}

static inline int jpg_get_bits(jpg_t *j, int n) {
	if (j->bc < n) {
		jpg_refill(j);
	}
	int v = (int)(j->bb >> (64 - n));
	j->bb <<= n;
	j->bc -= n;
	return v;
}

static inline int jpg_extend(int v, int n) {
	return v < (1 << (n - 1)) ? v - (1 << n) + 1 : v;
}

static inline int jpg_huff_decode(jpg_t *j, const jpg_huff_t *h) {
	if (j->bc < 16) {
		jpg_refill(j);
	}
	uint16_t f = h->fast[j->bb >> (64 - JPG_FAST_BITS)];
	if (f) {
		int bits = f >> 8;
		j->bb <<= bits;
		j->bc -= bits;
		return f & 0xff;
	}
	uint32_t c16 = (uint32_t)(j->bb >> 48);
	int      k   = JPG_FAST_BITS + 1;
	while (c16 >= h->maxcode[k]) {
		++k;
	}
	int idx = k <= 16 ? ((int)(c16 >> (16 - k)) + h->delta[k]) : -1;
	if (idx < 0 || idx >= h->num_vals) {
		return -1;
	}
	j->bb <<= k;
	j->bc -= k;
	return h->vals[idx];
}

static void jpg_reset_entropy(jpg_t *j) {
	j->bb      = 0;
	j->bc      = 0;
	j->marker  = 0;
	j->nomore  = false;
	j->eob_run = 0;
	j->todo    = j->restart_interval ? j->restart_interval : 0x7fffffff;
	for (int i = 0; i < 4; ++i) {
		j->comp[i].dc_pred = 0;
	}
}

static void jpg_check_restart(jpg_t *j) {
	if (--j->todo > 0) {
		return;
	}
	if (j->marker == 0) {
		while (j->ip + 1 < j->ie) {
			if (j->ip[0] == 0xff && j->ip[1] != 0 && j->ip[1] != 0xff) {
				j->marker = j->ip[1];
				j->ip += 2;
				break;
			}
			++j->ip;
		}
	}
	if (j->marker >= 0xd0 && j->marker <= 0xd7) {
		jpg_reset_entropy(j);
	}
	else {
		j->todo = 0x7fffffff;
	}
}

#ifdef IMG_SSE2
#define JPG_T8(r0, r1, r2, r3, r4, r5, r6, r7)                                          \
	do {                                                                                \
		__m128i _t0 = _mm_unpacklo_epi16(r0, r1), _t1 = _mm_unpackhi_epi16(r0, r1);     \
		__m128i _t2 = _mm_unpacklo_epi16(r2, r3), _t3 = _mm_unpackhi_epi16(r2, r3);     \
		__m128i _t4 = _mm_unpacklo_epi16(r4, r5), _t5 = _mm_unpackhi_epi16(r4, r5);     \
		__m128i _t6 = _mm_unpacklo_epi16(r6, r7), _t7 = _mm_unpackhi_epi16(r6, r7);     \
		__m128i _u0 = _mm_unpacklo_epi32(_t0, _t2), _u1 = _mm_unpackhi_epi32(_t0, _t2); \
		__m128i _u2 = _mm_unpacklo_epi32(_t1, _t3), _u3 = _mm_unpackhi_epi32(_t1, _t3); \
		__m128i _u4 = _mm_unpacklo_epi32(_t4, _t6), _u5 = _mm_unpackhi_epi32(_t4, _t6); \
		__m128i _u6 = _mm_unpacklo_epi32(_t5, _t7), _u7 = _mm_unpackhi_epi32(_t5, _t7); \
		r0 = _mm_unpacklo_epi64(_u0, _u4);                                              \
		r1 = _mm_unpackhi_epi64(_u0, _u4);                                              \
		r2 = _mm_unpacklo_epi64(_u1, _u5);                                              \
		r3 = _mm_unpackhi_epi64(_u1, _u5);                                              \
		r4 = _mm_unpacklo_epi64(_u2, _u6);                                              \
		r5 = _mm_unpackhi_epi64(_u2, _u6);                                              \
		r6 = _mm_unpacklo_epi64(_u3, _u7);                                              \
		r7 = _mm_unpackhi_epi64(_u3, _u7);                                              \
	} while (0)

#define JPG_MH(x, c) _mm_mulhi_epi16((x), _mm_set1_epi16((c)))
#define JPG_ODD_TERMS(r, a, b, c, d)                                                        \
	__m128i a = _mm_add_epi16(r, JPG_MH(r, 25365)), b = _mm_add_epi16(r, JPG_MH(r, 11526)); \
	__m128i c = _mm_sub_epi16(r, JPG_MH(r, 14045)), d = JPG_MH(r, 18081);
#define JPG_IDCT1D_SSE2(r0, r1, r2, r3, r4, r5, r6, r7)                                                          \
	do {                                                                                                         \
		__m128i _t0 = _mm_add_epi16(r0, r4), _t1 = _mm_sub_epi16(r0, r4);                                        \
		__m128i _t2 = _mm_sub_epi16(_mm_sub_epi16(r2, JPG_MH(r2, 30068)), _mm_add_epi16(r6, JPG_MH(r6, 20091))); \
		__m128i _t3 = _mm_add_epi16(_mm_add_epi16(r2, JPG_MH(r2, 20091)), _mm_sub_epi16(r6, JPG_MH(r6, 30068))); \
		__m128i _e0 = _mm_add_epi16(_t0, _t3), _e3 = _mm_sub_epi16(_t0, _t3);                                    \
		__m128i _e1 = _mm_add_epi16(_t1, _t2), _e2 = _mm_sub_epi16(_t1, _t2);                                    \
		JPG_ODD_TERMS(r1, _a1, _b1, _c1, _d1)                                                                    \
		JPG_ODD_TERMS(r3, _a3, _b3, _c3, _d3)                                                                    \
		JPG_ODD_TERMS(r5, _a5, _b5, _c5, _d5)                                                                    \
		JPG_ODD_TERMS(r7, _a7, _b7, _c7, _d7)                                                                    \
		__m128i _o0 = _mm_add_epi16(_mm_add_epi16(_a1, _b3), _mm_add_epi16(_c5, _d7));                           \
		__m128i _o1 = _mm_sub_epi16(_mm_sub_epi16(_b1, _d3), _mm_add_epi16(_a5, _c7));                           \
		__m128i _o2 = _mm_add_epi16(_mm_sub_epi16(_c1, _a3), _mm_add_epi16(_d5, _b7));                           \
		__m128i _o3 = _mm_sub_epi16(_mm_add_epi16(_mm_sub_epi16(_d1, _c3), _b5), _a7);                           \
		r0          = _mm_add_epi16(_e0, _o0);                                                                   \
		r7          = _mm_sub_epi16(_e0, _o0);                                                                   \
		r1          = _mm_add_epi16(_e1, _o1);                                                                   \
		r6          = _mm_sub_epi16(_e1, _o1);                                                                   \
		r2          = _mm_add_epi16(_e2, _o2);                                                                   \
		r5          = _mm_sub_epi16(_e2, _o2);                                                                   \
		r3          = _mm_add_epi16(_e3, _o3);                                                                   \
		r4          = _mm_sub_epi16(_e3, _o3);                                                                   \
	} while (0)

static void jpg_idct_block(uint8_t *restrict out, int stride, const int16_t *restrict data, bool dc_only) {
	if (dc_only) {
		uint8_t v = img_clamp8(((data[0] + 4) >> 3) + 128);
		for (int y = 0; y < 8; ++y) {
			memset(out + y * stride, v, 8);
		}
		return;
	}
	__m128i r0 = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(data + 0)), 1);
	__m128i r1 = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(data + 8)), 1);
	__m128i r2 = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(data + 16)), 1);
	__m128i r3 = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(data + 24)), 1);
	__m128i r4 = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(data + 32)), 1);
	__m128i r5 = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(data + 40)), 1);
	__m128i r6 = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(data + 48)), 1);
	__m128i r7 = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(data + 56)), 1);
	JPG_IDCT1D_SSE2(r0, r1, r2, r3, r4, r5, r6, r7);
	JPG_T8(r0, r1, r2, r3, r4, r5, r6, r7);
	JPG_IDCT1D_SSE2(r0, r1, r2, r3, r4, r5, r6, r7);
	__m128i bias = _mm_set1_epi16(8 + (128 << 4)), zero = _mm_setzero_si128();
	__m128i rv[8] = {r0, r1, r2, r3, r4, r5, r6, r7};
	for (int i = 0; i < 8; ++i) {
		_mm_storel_epi64((__m128i *)(out + stride * i), _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(rv[i], bias), 4), zero));
	}
}
#else
#define JPG_F2F(x) ((int)((x) * 4096.0 + 0.5))
#define JPG_IDCT_1D(s0, s1, s2, s3, s4, s5, s6, s7)                                \
	int p2 = (s2), p3 = (s6), p1 = (p2 + p3) * JPG_F2F(0.5411961);                 \
	int t2 = p1 + p3 * JPG_F2F(-1.847759065), t3 = p1 + p2 * JPG_F2F(0.765366865); \
	int x0 = ((s0) + (s4)) << 12, x1 = ((s0) - (s4)) << 12;                        \
	int t0 = x0 + t3, t1 = x0 - t3, u0 = x1 + t2, u1 = x1 - t2;                    \
	int q0 = (s7), q1 = (s5), q2 = (s3), q3 = (s1);                                \
	int p4 = q0 + q2, p5 = q1 + q3, p6 = q0 + q3, p7 = q1 + q2;                    \
	int p8 = (p4 + p5) * JPG_F2F(1.175875602);                                     \
	q0 *= JPG_F2F(0.298631336);                                                    \
	q1 *= JPG_F2F(2.053119869);                                                    \
	q2 *= JPG_F2F(3.072711026);                                                    \
	q3 *= JPG_F2F(1.501321110);                                                    \
	p6 = p8 + p6 * JPG_F2F(-0.899976223);                                          \
	p7 = p8 + p7 * JPG_F2F(-2.562915447);                                          \
	p4 *= JPG_F2F(-1.961570560);                                                   \
	p5 *= JPG_F2F(-0.390180644);                                                   \
	q3 += p6 + p5;                                                                 \
	q2 += p7 + p4;                                                                 \
	q1 += p7 + p5;                                                                 \
	q0 += p6 + p4;

static void jpg_idct_block(uint8_t *restrict out, int stride, const int16_t *restrict data, bool dc_only) {
	if (dc_only) {
		uint8_t v = img_clamp8(((data[0] + 4) >> 3) + 128);
		for (int y = 0; y < 8; ++y) {
			memset(out + y * stride, v, 8);
		}
		return;
	}
	int tmp[64], tr[64];
	for (int i = 0; i < 8; ++i) {
		JPG_IDCT_1D(data[i], data[8 + i], data[16 + i], data[24 + i], data[32 + i], data[40 + i], data[48 + i], data[56 + i])
		t0 += 512;
		t1 += 512;
		u0 += 512;
		u1 += 512;
		tmp[i]      = (t0 + q3) >> 10;
		tmp[56 + i] = (t0 - q3) >> 10;
		tmp[8 + i]  = (u0 + q2) >> 10;
		tmp[48 + i] = (u0 - q2) >> 10;
		tmp[16 + i] = (u1 + q1) >> 10;
		tmp[40 + i] = (u1 - q1) >> 10;
		tmp[24 + i] = (t1 + q0) >> 10;
		tmp[32 + i] = (t1 - q0) >> 10;
	}
	for (int r = 0; r < 8; ++r) {
		for (int c = 0; c < 8; ++c) {
			tr[r * 8 + c] = tmp[c * 8 + r];
		}
	}
	for (int i = 0; i < 8; ++i) {
		JPG_IDCT_1D(tr[i], tr[8 + i], tr[16 + i], tr[24 + i], tr[32 + i], tr[40 + i], tr[48 + i], tr[56 + i])
		int b = 65536 + (128 << 17);
		t0 += b;
		t1 += b;
		u0 += b;
		u1 += b;
		out[0 * stride + i] = img_clamp8((t0 + q3) >> 17);
		out[7 * stride + i] = img_clamp8((t0 - q3) >> 17);
		out[1 * stride + i] = img_clamp8((u0 + q2) >> 17);
		out[6 * stride + i] = img_clamp8((u0 - q2) >> 17);
		out[2 * stride + i] = img_clamp8((u1 + q1) >> 17);
		out[5 * stride + i] = img_clamp8((u1 - q1) >> 17);
		out[3 * stride + i] = img_clamp8((t1 + q0) >> 17);
		out[4 * stride + i] = img_clamp8((t1 - q0) >> 17);
	}
}
#endif

static bool jpg_decode_block_baseline(jpg_t *restrict j, int16_t *restrict block, int ci, bool *dc_only) {
	jpg_comp_t       *c   = &j->comp[ci];
	const jpg_huff_t *hac = &j->huff_ac[c->ta];
	const uint16_t   *dq  = j->dq[c->tq];

	memset(block, 0, 64 * sizeof(int16_t));
	int t = jpg_huff_decode(j, &j->huff_dc[c->td]);
	if (t < 0 || t > 15) {
		return false;
	}
	c->dc_pred += t ? jpg_extend(jpg_get_bits(j, t), t) : 0;
	block[0] = (int16_t)(c->dc_pred * dq[0]);

	bool     any_ac = false;
	uint64_t bb     = j->bb;
	int      bc = j->bc, k = 1;
	do {
		if (bc < 16) {
			j->bb = bb;
			j->bc = bc;
			jpg_refill(j);
			bb = j->bb;
			bc = j->bc;
		}
		int16_t fa = hac->fast_ac[bb >> (64 - JPG_FAST_BITS)];
		if (fa) {
			k += (fa >> 4) & 15;
			if (k >= 64) {
				break;
			}
			bb <<= (fa & 15);
			bc -= (fa & 15);
			block[jpg_unzig_t[k]] = (int16_t)((fa >> 8) * dq[k]);
			any_ac                = true;
			++k;
		}
		else {
			j->bb  = bb;
			j->bc  = bc;
			int rs = jpg_huff_decode(j, hac);
			if (rs < 0) {
				return false;
			}
			int s = rs & 15, r = rs >> 4;
			if (s == 0) {
				bb = j->bb;
				bc = j->bc;
				if (r != 15) {
					break;
				}
				k += 16;
			}
			else {
				k += r;
				if (k >= 64) {
					bb = j->bb;
					bc = j->bc;
					break;
				}
				int v                 = jpg_extend(jpg_get_bits(j, s), s);
				bb                    = j->bb;
				bc                    = j->bc;
				block[jpg_unzig_t[k]] = (int16_t)(v * dq[k]);
				any_ac                = true;
				++k;
			}
		}
	} while (k < 64);
	j->bb    = bb;
	j->bc    = bc;
	*dc_only = !any_ac;
	return true;
}

static bool jpg_decode_block_prog_dc(jpg_t *j, int16_t block[64], int ci) {
	jpg_comp_t *c = &j->comp[ci];
	if (j->succ_high == 0) {
		int t = jpg_huff_decode(j, &j->huff_dc[c->td]);
		if (t < 0 || t > 15) {
			return false;
		}
		c->dc_pred += t ? jpg_extend(jpg_get_bits(j, t), t) : 0;
		block[0] = (int16_t)(c->dc_pred * (1 << j->succ_low));
	}
	else if (jpg_get_bits(j, 1)) {
		block[0] += (int16_t)(1 << j->succ_low);
	}
	return true;
}

static bool jpg_decode_block_prog_ac(jpg_t *j, int16_t block[64], int ci) {
	const jpg_huff_t *hac = &j->huff_ac[j->comp[ci].ta];
	int               k = j->spec_start, end = j->spec_end, bit = 1 << j->succ_low;

	if (j->succ_high == 0) {
		if (j->eob_run > 0) {
			--j->eob_run;
			return true;
		}
		uint64_t bb = j->bb;
		int      bc = j->bc;
		while (k <= end) {
			if (bc < 16) {
				j->bb = bb;
				j->bc = bc;
				jpg_refill(j);
				bb = j->bb;
				bc = j->bc;
			}
			int16_t fa = hac->fast_ac[bb >> (64 - JPG_FAST_BITS)];
			if (fa) {
				k += (fa >> 4) & 15;
				if (k > end) {
					break;
				}
				bb <<= (fa & 15);
				bc -= (fa & 15);
				block[k++] = (int16_t)((fa >> 8) * bit);
			}
			else {
				j->bb  = bb;
				j->bc  = bc;
				int rs = jpg_huff_decode(j, hac);
				if (rs < 0) {
					return false;
				}
				int s = rs & 15, r = rs >> 4;
				if (s == 0) {
					if (r < 15) {
						j->eob_run = (1 << r) - 1 + (r > 0 ? jpg_get_bits(j, r) : 0);
						bb         = j->bb;
						bc         = j->bc;
						break;
					}
					bb = j->bb;
					bc = j->bc;
					k += 16;
				}
				else {
					k += r;
					if (k > end) {
						bb = j->bb;
						bc = j->bc;
						break;
					}
					int v      = jpg_extend(jpg_get_bits(j, s), s);
					bb         = j->bb;
					bc         = j->bc;
					block[k++] = (int16_t)(v * bit);
				}
			}
		}
		j->bb = bb;
		j->bc = bc;
		return true;
	}

	if (j->eob_run > 0) {
		--j->eob_run;
		for (; k <= end; ++k) {
			if (block[k] != 0 && jpg_get_bits(j, 1)) {
				block[k] += block[k] > 0 ? (int16_t)bit : (int16_t)-bit;
			}
		}
		return true;
	}
	while (k <= end) {
		int rs = jpg_huff_decode(j, hac);
		if (rs < 0) {
			return false;
		}
		int s = rs & 15, r = rs >> 4, val = 0;
		if (s != 0) {
			if (s != 1) {
				return false;
			}
			val = jpg_get_bits(j, 1) ? bit : -bit;
		}
		else if (r != 15) {
			j->eob_run = (1 << r) + (r > 0 ? jpg_get_bits(j, r) : 0) - 1;
			for (; k <= end; ++k) {
				if (block[k] != 0 && jpg_get_bits(j, 1)) {
					block[k] += block[k] > 0 ? (int16_t)bit : (int16_t)-bit;
				}
			}
			break;
		}
		for (; k <= end; ++k) {
			if (block[k] != 0) {
				if (jpg_get_bits(j, 1) && (block[k] & bit) == 0) {
					block[k] += block[k] > 0 ? (int16_t)bit : (int16_t)-bit;
				}
			}
			else if (r-- == 0) {
				if (s) {
					block[k] = (int16_t)val;
				}
				++k;
				break;
			}
		}
	}
	return true;
}

static void jpg_upsample_2rows(uint8_t *restrict dst, const uint8_t *restrict s0, const uint8_t *restrict s1, int w, int hs, int vs) {
	if (hs == 1 && vs == 1) {
		memcpy(dst, s0, (size_t)w);
	}
	else if (hs == 2 && vs == 1) {
		int cw = (w + 1) >> 1;
		if (cw == 1) {
			dst[0] = s0[0];
			if (w > 1) {
				dst[1] = s0[0];
			}
			return;
		}
		dst[0] = s0[0];
		dst[1] = (uint8_t)((3 * s0[0] + s0[1] + 2) >> 2);
		for (int x = 1; x < cw - 1; ++x) {
			int cur        = 3 * s0[x] + 2;
			dst[x * 2]     = (uint8_t)((cur + s0[x - 1]) >> 2);
			dst[x * 2 + 1] = (uint8_t)((cur + s0[x + 1]) >> 2);
		}
		dst[(cw - 1) * 2] = (uint8_t)((3 * s0[cw - 1] + s0[cw - 2] + 2) >> 2);
		if (cw * 2 - 1 < w) {
			dst[cw * 2 - 1] = s0[cw - 1];
		}
	}
	else if (hs == 1 && vs == 2) {
		for (int x = 0; x < w; ++x) {
			dst[x] = (uint8_t)((3 * s0[x] + s1[x] + 2) >> 2);
		}
	}
	else if (hs == 2 && vs == 2) {
		int cw = (w + 1) >> 1;
		if (cw == 1) {
			uint8_t v = (uint8_t)((3 * s0[0] + s1[0] + 2) >> 2);
			dst[0]    = v;
			if (w > 1) {
				dst[1] = v;
			}
			return;
		}
		int t0 = 3 * s0[0] + s1[0], t1 = 3 * s0[1] + s1[1];
		dst[0] = (uint8_t)((t0 + 2) >> 2);
		dst[1] = (uint8_t)((3 * t0 + t1 + 8) >> 4);
		int x  = 1;
#ifdef IMG_SSE2
		__m128i zero = _mm_setzero_si128(), c8 = _mm_set1_epi16(8);
		for (; x + 8 < cw; x += 8) {
			__m128i a0 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(s0 + x - 1)), zero);
			__m128i a1 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(s1 + x - 1)), zero);
			__m128i b0 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(s0 + x)), zero);
			__m128i b1 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(s1 + x)), zero);
			__m128i c0 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(s0 + x + 1)), zero);
			__m128i c1 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(s1 + x + 1)), zero);
			__m128i ta = _mm_add_epi16(_mm_add_epi16(_mm_add_epi16(a0, a0), a0), a1);
			__m128i tb = _mm_add_epi16(_mm_add_epi16(_mm_add_epi16(b0, b0), b0), b1);
			__m128i tc = _mm_add_epi16(_mm_add_epi16(_mm_add_epi16(c0, c0), c0), c1);
			__m128i b3 = _mm_add_epi16(_mm_add_epi16(_mm_add_epi16(tb, tb), tb), c8);
			__m128i ev = _mm_packus_epi16(_mm_srli_epi16(_mm_add_epi16(b3, ta), 4), zero);
			__m128i od = _mm_packus_epi16(_mm_srli_epi16(_mm_add_epi16(b3, tc), 4), zero);
			_mm_storeu_si128((__m128i *)(dst + x * 2), _mm_unpacklo_epi8(ev, od));
		}
#endif
		for (; x < cw - 1; ++x) {
			int ta = 3 * s0[x - 1] + s1[x - 1], tb = 3 * s0[x] + s1[x], tc = 3 * s0[x + 1] + s1[x + 1];
			dst[x * 2]     = (uint8_t)((3 * tb + ta + 8) >> 4);
			dst[x * 2 + 1] = (uint8_t)((3 * tb + tc + 8) >> 4);
		}
		int tl = 3 * s0[cw - 1] + s1[cw - 1], tp = 3 * s0[cw - 2] + s1[cw - 2];
		dst[(cw - 1) * 2] = (uint8_t)((3 * tl + tp + 8) >> 4);
		if (cw * 2 - 1 < w) {
			dst[cw * 2 - 1] = (uint8_t)((tl + 2) >> 2);
		}
	}
	else {
		for (int x = 0; x < w; ++x) {
			dst[x] = s0[x / hs];
		}
	}
}

static void jpg_ycbcr_to_rgba(uint8_t *restrict dst, const uint8_t *restrict py, const uint8_t *restrict pcb, const uint8_t *restrict pcr, int w) {
	int x = 0;
#ifdef IMG_SSE2
	__m128i zero = _mm_setzero_si128(), c128 = _mm_set1_epi16(128), c1 = _mm_set1_epi16(1), alpha = _mm_set1_epi8((char)0xff);
	__m128i c_cr_r = _mm_set1_epi16(22970), c_cb_g = _mm_set1_epi16(-5638), c_cr_g = _mm_set1_epi16(-11700), c_cb_b = _mm_set1_epi16(29032);
	for (; x + 8 <= w; x += 8) {
		__m128i y  = _mm_add_epi16(_mm_slli_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(py + x)), zero), 1), c1);
		__m128i cb = _mm_slli_epi16(_mm_sub_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(pcb + x)), zero), c128), 3);
		__m128i cr = _mm_slli_epi16(_mm_sub_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(pcr + x)), zero), c128), 3);
		__m128i r  = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(y, _mm_mulhi_epi16(cr, c_cr_r)), 1), zero);
		__m128i g  = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(y, _mm_add_epi16(_mm_mulhi_epi16(cb, c_cb_g), _mm_mulhi_epi16(cr, c_cr_g))), 1), zero);
		__m128i b  = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(y, _mm_mulhi_epi16(cb, c_cb_b)), 1), zero);
		__m128i rg = _mm_unpacklo_epi8(r, g), ba = _mm_unpacklo_epi8(b, alpha);
		_mm_storeu_si128((__m128i *)(dst + x * 4), _mm_unpacklo_epi16(rg, ba));
		_mm_storeu_si128((__m128i *)(dst + x * 4 + 16), _mm_unpackhi_epi16(rg, ba));
	}
#endif
	for (; x < w; ++x) {
		int yv = ((int)py[x] << 16) + 32768, cb = (int)pcb[x] - 128, cr = (int)pcr[x] - 128;
		dst[x * 4 + 0] = img_clamp8((yv + 91881 * cr) >> 16);
		dst[x * 4 + 1] = img_clamp8((yv - 22554 * cb - 46802 * cr) >> 16);
		dst[x * 4 + 2] = img_clamp8((yv + 116130 * cb) >> 16);
		dst[x * 4 + 3] = 255;
	}
}

static void jpg_emit_row(const jpg_t *j, uint8_t *restrict dst, const uint8_t *src0[4], const uint8_t *src1[4], uint8_t *row, const int hs[4], const int vs[4],
                         bool is_rgb) {
	int w = j->w;
	if (j->ncomp == 1) {
		for (int x = 0; x < w; ++x) {
			dst[x * 4 + 0] = dst[x * 4 + 1] = dst[x * 4 + 2] = src0[0][x];
			dst[x * 4 + 3]                                   = 255;
		}
		return;
	}
	const uint8_t *p[4];
	for (int i = 0; i < j->ncomp; ++i) {
		if (hs[i] == 1 && vs[i] == 1) {
			p[i] = src0[i];
		}
		else {
			jpg_upsample_2rows(row + i * w, src0[i], src1[i], w, hs[i], vs[i]);
			p[i] = row + i * w;
		}
	}
	if (j->ncomp == 3) {
		if (is_rgb) {
			for (int x = 0; x < w; ++x) {
				dst[x * 4 + 0] = p[0][x];
				dst[x * 4 + 1] = p[1][x];
				dst[x * 4 + 2] = p[2][x];
				dst[x * 4 + 3] = 255;
			}
		}
		else {
			jpg_ycbcr_to_rgba(dst, p[0], p[1], p[2], w);
		}
		return;
	}
	for (int x = 0; x < w; ++x) {
		int c0 = p[0][x], c1 = p[1][x], c2 = p[2][x], k = p[3][x];
		if (j->app14_transform != 0) {
			int yv = (c0 << 16) + 32768, cb = c1 - 128, cr = c2 - 128;
			c0 = 255 - img_clamp8((yv + 91881 * cr) >> 16);
			c1 = 255 - img_clamp8((yv - 22554 * cb - 46802 * cr) >> 16);
			c2 = 255 - img_clamp8((yv + 116130 * cb) >> 16);
		}
		dst[x * 4 + 0] = (uint8_t)((c0 * k + 127) / 255);
		dst[x * 4 + 1] = (uint8_t)((c1 * k + 127) / 255);
		dst[x * 4 + 2] = (uint8_t)((c2 * k + 127) / 255);
		dst[x * 4 + 3] = 255;
	}
}

static bool jpg_parse_scan(jpg_t *j, uint8_t **stream_out) {
	if (j->ip + 2 > j->ie) {
		return false;
	}
	int slen = img_u16be(j->ip);
	if (j->ip + slen > j->ie || slen < 6) {
		return false;
	}
	int ns = j->ip[2];
	if (ns < 1 || ns > 4 || ns > j->ncomp || slen != 6 + 2 * ns) {
		return false;
	}
	j->scan_n = ns;
	for (int i = 0; i < ns; ++i) {
		int id = j->ip[3 + i * 2], td = j->ip[4 + i * 2] >> 4, ta = j->ip[4 + i * 2] & 15, ci = -1;
		for (int c = 0; c < j->ncomp; ++c) {
			if (j->comp[c].id == id) {
				ci = c;
				break;
			}
		}
		if (td > 3 || ta > 3 || ci < 0) {
			return false;
		}
		j->order[i]    = ci;
		j->comp[ci].td = td;
		j->comp[ci].ta = ta;
	}
	j->spec_start = j->ip[3 + ns * 2];
	j->spec_end   = j->ip[4 + ns * 2];
	j->succ_high  = j->ip[5 + ns * 2] >> 4;
	j->succ_low   = j->ip[5 + ns * 2] & 15;
	j->ip += slen;

	if (j->spec_start > 63 || j->spec_end > 63 || j->spec_start > j->spec_end) {
		return false;
	}
	for (int i = 0; i < ns; ++i) {
		jpg_comp_t *c = &j->comp[j->order[i]];
		if (!j->dq_valid[c->tq] || (j->spec_start == 0 && j->succ_high == 0 && !j->huff_dc[c->td].valid) ||
		    ((!j->progressive || j->spec_start > 0) && !j->huff_ac[c->ta].valid)) {
			return false;
		}
	}

	jpg_reset_entropy(j);

	// Fast MCU-row streaming for single-scan baseline JPEG
	if (!j->progressive && ns == j->ncomp && stream_out && !*stream_out) {
		int  hs[4], vs[4];
		bool need_delay = false;
		for (int i = 0; i < j->ncomp; ++i) {
			jpg_comp_t *c = &j->comp[i];
			hs[i]         = j->max_h / c->hs;
			vs[i]         = j->max_v / c->vs;
			need_delay |= (vs[i] == 2);
			c->strip    = (uint8_t *)malloc((size_t)(c->vs * 8) * (size_t)c->stride);
			c->prev_row = (uint8_t *)malloc((size_t)c->stride);
			if (!c->strip || !c->prev_row) {
				return false;
			}
		}
		uint8_t *out = (uint8_t *)malloc((size_t)j->w * (size_t)j->h * 4), *row_buf = (uint8_t *)malloc((size_t)j->w * 4);
		if (!out || !row_buf) {
			free(out);
			free(row_buf);
			return false;
		}
		bool    is_rgb   = (j->ncomp == 3 && (j->rgb_ids || (j->app14_transform == 0 && !j->jfif)));
		int     mcu_rows = j->max_v * 8;
		int16_t blk[64];

		for (int my = 0; my < j->mcu_h; ++my) {
			for (int mx = 0; mx < j->mcu_w; ++mx) {
				for (int i = 0; i < ns; ++i) {
					int         ci = j->order[i];
					jpg_comp_t *c  = &j->comp[ci];
					for (int vy = 0; vy < c->vs; ++vy) {
						for (int vx = 0; vx < c->hs; ++vx) {
							bool dc_only;
							if (!jpg_decode_block_baseline(j, blk, ci, &dc_only)) {
								free(out);
								free(row_buf);
								return false;
							}
							jpg_idct_block(c->strip + (size_t)vy * 8 * (size_t)c->stride + (size_t)(mx * c->hs + vx) * 8, c->stride, blk, dc_only);
						}
					}
				}
				jpg_check_restart(j);
			}
			int y_base = my * mcu_rows;
			if (need_delay && my > 0 && y_base - 1 < j->h) {
				const uint8_t *s0[4], *s1[4];
				for (int i = 0; i < j->ncomp; ++i) {
					s0[i] = j->comp[i].prev_row;
					s1[i] = vs[i] == 2 ? j->comp[i].strip : j->comp[i].prev_row;
				}
				jpg_emit_row(j, out + (size_t)(y_base - 1) * (size_t)j->w * 4, s0, s1, row_buf, hs, vs, is_rgb);
			}
			int y_end    = y_base + mcu_rows > j->h ? j->h : y_base + mcu_rows;
			int emit_end = (need_delay && my < j->mcu_h - 1 && y_end == y_base + mcu_rows) ? (y_end - 1) : y_end;
			for (int y = y_base; y < emit_end; ++y) {
				int            ly = y - y_base;
				const uint8_t *s0[4], *s1[4];
				for (int i = 0; i < j->ncomp; ++i) {
					jpg_comp_t *c = &j->comp[i];
					if (vs[i] == 2) {
						int cy = ly >> 1, ny = (ly & 1) ? cy + 1 : cy - 1;
						s0[i] = c->strip + (size_t)cy * (size_t)c->stride;
						s1[i] = ny < 0 ? (my > 0 ? c->prev_row : s0[i]) : (y + 1 >= j->h ? s0[i] : c->strip + (size_t)ny * (size_t)c->stride);
					}
					else {
						s0[i] = s1[i] = c->strip + (size_t)(vs[i] == 1 ? ly : ly / vs[i]) * (size_t)c->stride;
					}
				}
				jpg_emit_row(j, out + (size_t)y * (size_t)j->w * 4, s0, s1, row_buf, hs, vs, is_rgb);
			}
			if (need_delay && my < j->mcu_h - 1) {
				for (int i = 0; i < j->ncomp; ++i) {
					jpg_comp_t *c = &j->comp[i];
					memcpy(c->prev_row, c->strip + (size_t)(c->vs * 8 - 1) * (size_t)c->stride, (size_t)c->stride);
				}
			}
		}
		free(row_buf);
		*stream_out = out;
		return true;
	}

	int16_t blk[64];
	if (!j->progressive) {
		for (int i = 0; i < ns; ++i) {
			jpg_comp_t *c = &j->comp[j->order[i]];
			if (!c->plane && !(c->plane = (uint8_t *)calloc((size_t)c->ch * 8, (size_t)c->stride))) {
				return false;
			}
		}
	}
	else if (ns > 1 && j->spec_start != 0) {
		return false;
	}

	if (ns == 1) {
		int         ci = j->order[0];
		jpg_comp_t *c  = &j->comp[ci];
		int         bx = (c->w + 7) >> 3, by = (c->h + 7) >> 3;
		for (int my = 0; my < by; ++my) {
			for (int mx = 0; mx < bx; ++mx) {
				if (j->progressive) {
					int16_t *cb = c->coeff + ((size_t)my * (size_t)c->cw + (size_t)mx) * 64;
					if (!(j->spec_start == 0 ? jpg_decode_block_prog_dc(j, cb, ci) : jpg_decode_block_prog_ac(j, cb, ci))) {
						return false;
					}
				}
				else {
					bool dc_only;
					if (!jpg_decode_block_baseline(j, blk, ci, &dc_only)) {
						return false;
					}
					jpg_idct_block(c->plane + (size_t)my * 8 * (size_t)c->stride + (size_t)mx * 8, c->stride, blk, dc_only);
				}
				jpg_check_restart(j);
			}
		}
	}
	else {
		for (int my = 0; my < j->mcu_h; ++my) {
			for (int mx = 0; mx < j->mcu_w; ++mx) {
				for (int i = 0; i < ns; ++i) {
					int         ci = j->order[i];
					jpg_comp_t *c  = &j->comp[ci];
					for (int vy = 0; vy < c->vs; ++vy) {
						for (int vx = 0; vx < c->hs; ++vx) {
							if (j->progressive) {
								int16_t *cb = c->coeff + ((size_t)(my * c->vs + vy) * (size_t)c->cw + (size_t)(mx * c->hs + vx)) * 64;
								if (!jpg_decode_block_prog_dc(j, cb, ci)) {
									return false;
								}
							}
							else {
								bool dc_only;
								if (!jpg_decode_block_baseline(j, blk, ci, &dc_only)) {
									return false;
								}
								jpg_idct_block(c->plane + (size_t)(my * c->vs + vy) * 8 * (size_t)c->stride + (size_t)(mx * c->hs + vx) * 8, c->stride, blk,
								               dc_only);
							}
						}
					}
				}
				jpg_check_restart(j);
			}
		}
	}
	return true;
}

static bool jpg_parse(const uint8_t *data, int len, bool info_only, uint8_t **out_px, int *out_w, int *out_h, int *out_comp) {
	if (len < 4 || data[0] != 0xff || data[1] != 0xd8) {
		return false;
	}
	jpg_t *j = (jpg_t *)calloc(1, sizeof(jpg_t));
	if (!j) {
		return false;
	}
	j->ip              = data + 2;
	j->ie              = data + len;
	j->app14_transform = -1;

	bool     has_sof = false, has_sos = false, ok = false;
	uint8_t *stream_out = NULL, *out = NULL;

	for (;;) {
		uint8_t m = j->marker;
		j->marker = 0;
		if (m == 0) {
			while (j->ip < j->ie && *j->ip != 0xff) {
				++j->ip;
			}
			while (j->ip < j->ie && *j->ip == 0xff) {
				++j->ip;
			}
			if (j->ip >= j->ie) {
				break;
			}
			m = *j->ip++;
		}
		if (m == 0xd9) {
			break;
		}
		if (m == 0 || (m >= 0xd0 && m <= 0xd8)) {
			continue;
		}
		if (m == 0xda) { // SOS
			if (!has_sof) {
				goto fail;
			}
			if (info_only) {
				break;
			}
			if (!jpg_parse_scan(j, &stream_out)) {
				goto fail;
			}
			has_sos = true;
			if (stream_out) {
				break;
			}
			continue;
		}
		if (j->ip + 2 > j->ie) {
			break;
		}
		int mlen = img_u16be(j->ip);
		if (mlen < 2 || j->ip + mlen > j->ie) {
			goto fail;
		}
		const uint8_t *mp = j->ip + 2, *me = j->ip + mlen;
		j->ip = me;

		if (m == 0xc0 || m == 0xc1 || m == 0xc2) {
			if (has_sof || mlen < 11 || mp[0] != 8) {
				goto fail;
			}
			j->progressive = (m == 0xc2);
			j->h           = img_u16be(mp + 1);
			j->w           = img_u16be(mp + 3);
			j->ncomp       = mp[5];
			if ((j->ncomp != 1 && j->ncomp != 3 && j->ncomp != 4) || mlen != 8 + 3 * j->ncomp || !img_check_dims(j->w, j->h, 4)) {
				goto fail;
			}
			int rgb_match = 0;
			j->max_h = j->max_v = 1;
			for (int i = 0; i < j->ncomp; ++i) {
				jpg_comp_t *c = &j->comp[i];
				c->id         = mp[6 + i * 3];
				c->hs         = mp[7 + i * 3] >> 4;
				c->vs         = mp[7 + i * 3] & 15;
				c->tq         = mp[8 + i * 3];
				if (c->hs < 1 || c->hs > 4 || c->vs < 1 || c->vs > 4 || c->tq > 3) {
					goto fail;
				}
				if (c->hs > j->max_h) {
					j->max_h = c->hs;
				}
				if (c->vs > j->max_v) {
					j->max_v = c->vs;
				}
				if (j->ncomp == 3 && c->id == "RGB"[i]) {
					++rgb_match;
				}
			}
			j->rgb_ids = (rgb_match == 3);
			has_sof    = true;
			if (info_only) {
				img_set_meta(j->w, j->h, j->ncomp >= 3 ? 3 : 1, out_w, out_h, out_comp);
				free(j);
				return true;
			}
			j->mcu_w = (j->w + j->max_h * 8 - 1) / (j->max_h * 8);
			j->mcu_h = (j->h + j->max_v * 8 - 1) / (j->max_v * 8);
			for (int i = 0; i < j->ncomp; ++i) {
				jpg_comp_t *c = &j->comp[i];
				c->w          = (j->w * c->hs + j->max_h - 1) / j->max_h;
				c->h          = (j->h * c->vs + j->max_v - 1) / j->max_v;
				c->cw         = j->mcu_w * c->hs;
				c->ch         = j->mcu_h * c->vs;
				c->stride     = c->cw * 8;
				if (j->progressive && !(c->coeff = (int16_t *)calloc((size_t)c->cw * (size_t)c->ch * 64, sizeof(int16_t)))) {
					goto fail;
				}
			}
		}
		else if ((m >= 0xc3 && m <= 0xcf) && m != 0xc4 && m != 0xc8 && m != 0xcc) {
			goto fail;
		}
		else if (m == 0xdb) { // DQT
			while (mp < me) {
				int pq = *mp >> 4, tq = *mp++ & 15;
				if (tq > 3 || pq > 1 || mp + 64 * (pq + 1) > me) {
					goto fail;
				}
				for (int i = 0; i < 64; ++i) {
					j->dq[tq][i] = pq ? img_u16be(mp + i * 2) : mp[i];
				}
				mp += 64 * (pq + 1);
				j->dq_valid[tq] = true;
			}
		}
		else if (m == 0xc4) { // DHT
			while (mp < me) {
				if (mp + 17 > me) {
					goto fail;
				}
				int            tc = *mp >> 4, th = *mp & 15, sum = 0;
				const uint8_t *cn = mp + 1;
				mp += 17;
				for (int i = 0; i < 16; ++i) {
					sum += cn[i];
				}
				if (tc > 1 || th > 3 || mp + sum > me || !jpg_build_huff(tc ? &j->huff_ac[th] : &j->huff_dc[th], cn, mp, tc != 0)) {
					goto fail;
				}
				mp += sum;
			}
		}
		else if (m == 0xdd) { // DRI
			if (mlen != 4) {
				goto fail;
			}
			j->restart_interval = img_u16be(mp);
		}
		else if (m == 0xe0 && mlen >= 7 && memcmp(mp, "JFIF", 5) == 0) {
			j->jfif = true;
		}
		else if (m == 0xee && mlen >= 14 && memcmp(mp, "Adobe", 5) == 0) {
			j->app14_transform = mp[11];
		}
	}

	if (!has_sof || !has_sos) {
		goto fail;
	}

	out = stream_out;
	if (!out) {
		if (j->progressive) {
			int16_t blk[64];
			for (int ci = 0; ci < j->ncomp; ++ci) {
				jpg_comp_t *c = &j->comp[ci];
				if (!(c->plane = (uint8_t *)malloc((size_t)c->ch * 8 * (size_t)c->stride))) {
					goto fail;
				}
				const uint16_t *dq = j->dq[c->tq];
				for (int my = 0; my < c->ch; ++my) {
					for (int mx = 0; mx < c->cw; ++mx) {
						const int16_t *src    = c->coeff + ((size_t)my * (size_t)c->cw + (size_t)mx) * 64;
						bool           any_ac = false;
						blk[0]                = (int16_t)(src[0] * dq[0]);
						for (int k = 1; k < 64; ++k) {
							int16_t v           = (int16_t)(src[k] * dq[k]);
							blk[jpg_unzig_t[k]] = v;
							any_ac |= (v != 0);
						}
						jpg_idct_block(c->plane + (size_t)my * 8 * (size_t)c->stride + (size_t)mx * 8, c->stride, blk, !any_ac);
					}
				}
			}
		}
		out          = (uint8_t *)malloc((size_t)j->w * (size_t)j->h * 4);
		uint8_t *row = (uint8_t *)malloc((size_t)j->w * 4);
		if (!out || !row) {
			free(row);
			goto fail;
		}
		bool is_rgb = (j->ncomp == 3 && (j->rgb_ids || (j->app14_transform == 0 && !j->jfif)));
		int  hs[4], vs[4];
		for (int i = 0; i < j->ncomp; ++i) {
			hs[i] = j->max_h / j->comp[i].hs;
			vs[i] = j->max_v / j->comp[i].vs;
			if (!j->comp[i].plane) {
				j->comp[i].plane = (uint8_t *)calloc((size_t)j->comp[i].ch * 8, (size_t)j->comp[i].stride);
			}
		}
		for (int y = 0; y < j->h; ++y) {
			const uint8_t *s0[4], *s1[4];
			for (int i = 0; i < j->ncomp; ++i) {
				jpg_comp_t *c = &j->comp[i];
				if (vs[i] == 2) {
					int cy = y >> 1, ny = (y & 1) ? (cy + 1 < c->h ? cy + 1 : cy) : (cy > 0 ? cy - 1 : 0);
					s0[i] = c->plane + (size_t)cy * (size_t)c->stride;
					s1[i] = c->plane + (size_t)ny * (size_t)c->stride;
				}
				else {
					s0[i] = s1[i] = c->plane + (size_t)(vs[i] == 1 ? y : y / vs[i]) * (size_t)c->stride;
				}
			}
			jpg_emit_row(j, out + (size_t)y * (size_t)j->w * 4, s0, s1, row, hs, vs, is_rgb);
		}
		free(row);
	}

	img_set_meta(j->w, j->h, j->ncomp >= 3 ? 3 : 1, out_w, out_h, out_comp);
	*out_px    = out;
	out        = NULL;
	stream_out = NULL;
	ok         = true;
fail:
	free(out ? out : stream_out);
	for (int i = 0; i < 4; ++i) {
		free(j->comp[i].plane);
		free(j->comp[i].strip);
		free(j->comp[i].prev_row);
		free(j->comp[i].coeff);
	}
	free(j);
	return ok;
}

// --- Radiance HDR ---

static inline float hdr_exp_scale(uint8_t e) {
	if (e == 0) {
		return 0.0f;
	}
	uint32_t bits = e >= 10 ? ((uint32_t)(e - 9) << 23) : (1u << (13 + e));
	float    f;
	memcpy(&f, &bits, 4);
	return f;
}

bool iron_image_is_hdr(const uint8_t *data, int len) {
	return data && ((len >= 11 && memcmp(data, "#?RADIANCE\n", 11) == 0) || (len >= 7 && memcmp(data, "#?RGBE\n", 7) == 0));
}

static bool hdr_parse(const uint8_t *data, int len, bool info_only, float **out_px, int *out_w, int *out_h, int *out_comp) {
	if (!iron_image_is_hdr(data, len)) {
		return false;
	}
	const uint8_t *ip = data, *ie = data + len;
	while (ip < ie && *ip != '\n') {
		++ip;
	}
	if (ip >= ie) {
		return false;
	}
	++ip;

	bool valid_fmt = false;
	while (ip < ie) {
		const uint8_t *ls = ip;
		while (ip < ie && *ip != '\n') {
			++ip;
		}
		int llen = (int)(ip - ls);
		if (llen > 0 && ls[llen - 1] == '\r') {
			--llen;
		}
		if (ip < ie) {
			++ip;
		}
		if (llen == 0) {
			break;
		}
		if (llen == 22 && memcmp(ls, "FORMAT=32-bit_rle_rgbe", 22) == 0) {
			valid_fmt = true;
		}
	}
	if (!valid_fmt || ip >= ie) {
		return false;
	}

	char line[128], *endp = NULL;
	int  li = 0;
	while (ip < ie && *ip != '\n' && li < 127) {
		line[li++] = (char)*ip++;
	}
	line[li] = 0;
	if (ip < ie) {
		++ip;
	}
	if (strncmp(line, "-Y ", 3) != 0) {
		return false;
	}
	int h = (int)strtol(line + 3, &endp, 10);
	while (*endp == ' ') {
		++endp;
	}
	if (strncmp(endp, "+X ", 3) != 0) {
		return false;
	}
	int w = (int)strtol(endp + 3, &endp, 10);
	if (!img_check_dims(w, h, 16)) {
		return false;
	}
	img_set_meta(w, h, 3, out_w, out_h, out_comp);
	if (info_only) {
		return true;
	}

	float *out = (float *)malloc((size_t)w * (size_t)h * 4 * sizeof(float));
	if (!out) {
		return false;
	}
	if (!(w >= 8 && w <= 32767 && ip + 4 <= ie && ip[0] == 2 && ip[1] == 2 && (ip[2] & 0x80) == 0)) {
		for (size_t i = 0, n = (size_t)w * (size_t)h; i < n; ++i, ip += 4) {
			if (ip + 4 > ie) {
				free(out);
				return false;
			}
			float f        = hdr_exp_scale(ip[3]);
			out[i * 4 + 0] = ip[0] * f;
			out[i * 4 + 1] = ip[1] * f;
			out[i * 4 + 2] = ip[2] * f;
			out[i * 4 + 3] = 1.0f;
		}
		*out_px = out;
		return true;
	}

	uint8_t *scan = (uint8_t *)malloc((size_t)w * 4);
	if (!scan) {
		free(out);
		return false;
	}
	uint8_t *cr = scan, *cg = scan + w, *cb = scan + w * 2, *ce = scan + w * 3;
	for (int y = 0; y < h; ++y) {
		if (ip + 4 > ie || ip[0] != 2 || ip[1] != 2 || (((int)ip[2] << 8) | ip[3]) != w) {
			free(scan);
			free(out);
			return false;
		}
		ip += 4;
		for (int k = 0; k < 4; ++k) {
			uint8_t *ch = scan + (size_t)k * (size_t)w;
			for (int x = 0; x < w;) {
				if (ip >= ie) {
					free(scan);
					free(out);
					return false;
				}
				int cnt = *ip++;
				if (cnt > 128) {
					cnt -= 128;
					if (x + cnt > w || ip >= ie) {
						free(scan);
						free(out);
						return false;
					}
					memset(ch + x, *ip++, (size_t)cnt);
				}
				else {
					if (cnt == 0 || x + cnt > w || ip + cnt > ie) {
						free(scan);
						free(out);
						return false;
					}
					memcpy(ch + x, ip, (size_t)cnt);
					ip += cnt;
				}
				x += cnt;
			}
		}
		float *dst = out + (size_t)y * (size_t)w * 4;
		for (int x = 0; x < w; ++x) {
			float f        = hdr_exp_scale(ce[x]);
			dst[x * 4 + 0] = cr[x] * f;
			dst[x * 4 + 1] = cg[x] * f;
			dst[x * 4 + 2] = cb[x] * f;
			dst[x * 4 + 3] = 1.0f;
		}
	}
	free(scan);
	*out_px = out;
	return true;
}

// --- BMP ---

static void bmp_mask_info(uint32_t m, int *shift, uint32_t *maxv) {
	int s = 0;
	if (m) {
		while ((m & 1u) == 0) {
			m >>= 1;
			++s;
		}
	}
	*shift = s;
	*maxv  = m;
}

static inline uint8_t bmp_scale_ch(uint32_t v, int shift, uint32_t maxv) {
	if (!maxv) {
		return 0;
	}
	uint32_t x = (v >> shift) & maxv;
	return maxv == 255 ? (uint8_t)x : (uint8_t)((x * 255u + (maxv >> 1)) / maxv);
}

static bool bmp_parse(const uint8_t *data, int len, bool info_only, uint8_t **out_px, int *out_w, int *out_h, int *out_comp) {
	if (len < 26 || data[0] != 'B' || data[1] != 'M') {
		return false;
	}
	uint32_t px_off = img_u32le(data + 10), hsz = img_u32le(data + 14);
	if ((hsz != 12 && hsz != 40 && hsz != 52 && hsz != 56 && hsz != 108 && hsz != 124) || 14u + hsz > (uint32_t)len) {
		return false;
	}

	int      w, h, bpp, comp_mode = 0, pal_entries = 0, pal_stride = 4;
	bool     top_down = false;
	uint32_t mr = 0, mg = 0, mb = 0, ma = 0;
	if (hsz == 12) {
		w          = img_u16le(data + 18);
		h          = img_u16le(data + 20);
		bpp        = img_u16le(data + 24);
		pal_stride = 3;
	}
	else {
		w           = (int)img_u32le(data + 18);
		int sh      = (int)img_u32le(data + 22);
		top_down    = sh < 0;
		h           = top_down ? -sh : sh;
		bpp         = img_u16le(data + 28);
		comp_mode   = (int)img_u32le(data + 30);
		pal_entries = (int)img_u32le(data + 46);
		if (hsz >= 52 || (comp_mode == 3 && 14 + hsz + 12 <= (uint32_t)len)) {
			mr = img_u32le(data + 54);
			mg = img_u32le(data + 58);
			mb = img_u32le(data + 62);
			ma = hsz >= 56 ? img_u32le(data + 66) : 0;
		}
	}
	if (!img_check_dims(w, h, 4) || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) || (comp_mode != 0 && comp_mode != 3)) {
		return false;
	}

	img_set_meta(w, h, (bpp == 32 && (comp_mode == 0 || ma != 0)) ? 4 : 3, out_w, out_h, out_comp);
	if (info_only) {
		return true;
	}
	if (px_off > (uint32_t)len) {
		return false;
	}

	uint8_t pal[256 * 4];
	memset(pal, 0, sizeof(pal));
	if (bpp <= 8) {
		int max_pal = 1 << bpp;
		if (pal_entries <= 0 || pal_entries > max_pal) {
			pal_entries = max_pal;
		}
		for (int i = 0; i < pal_entries; ++i) {
			uint32_t off = 14 + hsz + (uint32_t)(i * pal_stride);
			if (off + (uint32_t)pal_stride > (uint32_t)len) {
				break;
			}
			pal[i * 4 + 0] = data[off + 2];
			pal[i * 4 + 1] = data[off + 1];
			pal[i * 4 + 2] = data[off + 0];
			pal[i * 4 + 3] = 255;
		}
	}

	if (comp_mode == 0 && bpp == 16) {
		mr = 0x7c00;
		mg = 0x03e0;
		mb = 0x001f;
	}
	int      sr, sg, sb, sa, row_bytes = ((w * bpp + 31) >> 5) * 4;
	uint32_t xr, xg, xb, xa;
	bmp_mask_info(mr, &sr, &xr);
	bmp_mask_info(mg, &sg, &xg);
	bmp_mask_info(mb, &sb, &xb);
	bmp_mask_info(ma, &sa, &xa);
	bool     fast_bf32 = (bpp == 32 && xr == 255 && xg == 255 && xb == 255 && (ma == 0 || xa == 255));
	bool     any_alpha = false;
	uint8_t *out       = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
	if (!out) {
		return false;
	}

	const uint8_t *ip = data + px_off, *ie = data + len;
	for (int y = 0; y < h; ++y, ip += row_bytes) {
		if (ip + row_bytes > ie) {
			free(out);
			return false;
		}
		uint8_t *dst = out + (size_t)(top_down ? y : (h - 1 - y)) * (size_t)w * 4;
		if (bpp == 24) {
			for (int x = 0; x < w; ++x) {
				dst[x * 4 + 0] = ip[x * 3 + 2];
				dst[x * 4 + 1] = ip[x * 3 + 1];
				dst[x * 4 + 2] = ip[x * 3 + 0];
				dst[x * 4 + 3] = 255;
			}
		}
		else if (bpp == 32 && comp_mode == 0) {
			for (int x = 0; x < w; ++x) {
				uint8_t a = ip[x * 4 + 3];
				any_alpha |= (a != 0);
				dst[x * 4 + 0] = ip[x * 4 + 2];
				dst[x * 4 + 1] = ip[x * 4 + 1];
				dst[x * 4 + 2] = ip[x * 4 + 0];
				dst[x * 4 + 3] = a;
			}
		}
		else if (fast_bf32) {
			for (int x = 0; x < w; ++x) {
				uint32_t v     = img_u32le(ip + x * 4);
				dst[x * 4 + 0] = (uint8_t)(v >> sr);
				dst[x * 4 + 1] = (uint8_t)(v >> sg);
				dst[x * 4 + 2] = (uint8_t)(v >> sb);
				dst[x * 4 + 3] = ma ? (uint8_t)(v >> sa) : 255;
			}
		}
		else if (bpp == 32 || bpp == 16) {
			for (int x = 0; x < w; ++x) {
				uint32_t v     = bpp == 32 ? img_u32le(ip + x * 4) : img_u16le(ip + x * 2);
				dst[x * 4 + 0] = bmp_scale_ch(v, sr, xr);
				dst[x * 4 + 1] = bmp_scale_ch(v, sg, xg);
				dst[x * 4 + 2] = bmp_scale_ch(v, sb, xb);
				dst[x * 4 + 3] = ma ? bmp_scale_ch(v, sa, xa) : 255;
			}
		}
		else {
			for (int x = 0; x < w; ++x) {
				uint8_t idx = bpp == 8 ? ip[x] : (bpp == 4 ? ((x & 1) ? (ip[x >> 1] & 15) : (ip[x >> 1] >> 4)) : ((ip[x >> 3] >> (7 - (x & 7))) & 1));
				memcpy(dst + x * 4, pal + idx * 4, 4);
			}
		}
	}
	if (bpp == 32 && comp_mode == 0 && !any_alpha) {
		for (size_t i = 0, n = (size_t)w * (size_t)h; i < n; ++i) {
			out[i * 4 + 3] = 255;
		}
	}
	*out_px = out;
	return true;
}

// --- GIF (first frame) ---

static bool gif_parse(const uint8_t *data, int len, bool info_only, uint8_t **out_px, int *out_w, int *out_h, int *out_comp) {
	if (len < 13 || (memcmp(data, "GIF87a", 6) != 0 && memcmp(data, "GIF89a", 6) != 0)) {
		return false;
	}
	int w = img_u16le(data + 6), h = img_u16le(data + 8);
	if (!img_check_dims(w, h, 4)) {
		return false;
	}
	img_set_meta(w, h, 4, out_w, out_h, out_comp);
	if (info_only) {
		return true;
	}

	const uint8_t *ip = data + 13, *ie = data + len;
	uint8_t        gct[256 * 3], lct[256 * 3];
	memset(gct, 0, sizeof(gct));
	if (data[10] & 0x80) {
		int gsz = 3 * (1 << ((data[10] & 7) + 1));
		if (ip + gsz > ie) {
			return false;
		}
		memcpy(gct, ip, (size_t)gsz);
		ip += gsz;
	}

	int trans = -1;
	while (ip < ie) {
		uint8_t tag = *ip++;
		if (tag == 0x21) {
			if (ip >= ie) {
				return false;
			}
			uint8_t ext = *ip++;
			if (ext == 0xf9 && ip + 5 <= ie && ip[0] == 4 && (ip[1] & 1)) {
				trans = ip[4];
			}
			while (ip < ie && *ip != 0) {
				ip += 1 + *ip;
			}
			if (ip < ie) {
				++ip;
			}
		}
		else if (tag == 0x2c) {
			if (ip + 9 > ie) {
				return false;
			}
			int            fx = img_u16le(ip), fy = img_u16le(ip + 2), fw = img_u16le(ip + 4), fh = img_u16le(ip + 6);
			uint8_t        flags = ip[8];
			const uint8_t *pal   = gct;
			ip += 9;
			if (flags & 0x80) {
				int lsz = 3 * (1 << ((flags & 7) + 1));
				if (ip + lsz > ie) {
					return false;
				}
				memcpy(lct, ip, (size_t)lsz);
				ip += lsz;
				pal = lct;
			}
			if (ip >= ie) {
				return false;
			}
			int lzw_min = *ip++;
			if (lzw_min < 2 || lzw_min > 8) {
				return false;
			}

			uint8_t *out = (uint8_t *)calloc((size_t)w * (size_t)h, 4);
			if (!out) {
				return false;
			}
			int      clear = 1 << lzw_min, eoi = clear + 1, avail = eoi + 1, code_size = lzw_min + 1, code_mask = (1 << code_size) - 1, old_code = -1;
			uint16_t prefix[4096];
			uint8_t  suffix[4096], first[4096], stack[4096];
			for (int i = 0; i < clear; ++i) {
				prefix[i] = 0;
				suffix[i] = first[i] = (uint8_t)i;
			}

			static const int gy[4] = {0, 4, 2, 1}, gs[4] = {8, 8, 4, 2};
			uint32_t         bb = 0;
			int              bc = 0, sub_rem = 0, x = 0, y = 0, pass = 0, dy = (flags & 0x40) ? gy[0] : 0;
			while (y < fh) {
				while (bc < code_size) {
					if (sub_rem == 0) {
						if (ip >= ie || (sub_rem = *ip++) == 0) {
							*out_px = out;
							return true;
						}
						if (ip + sub_rem > ie) {
							sub_rem = (int)(ie - ip);
						}
					}
					bb |= (uint32_t)(*ip++) << bc;
					bc += 8;
					--sub_rem;
				}
				int code = (int)(bb & (uint32_t)code_mask);
				bb >>= code_size;
				bc -= code_size;
				if (code == clear) {
					code_size = lzw_min + 1;
					code_mask = (1 << code_size) - 1;
					avail     = eoi + 1;
					old_code  = -1;
					continue;
				}
				if (code == eoi || code > avail || code >= 4096) {
					break;
				}
				int sp = 0, c = code;
				if (code == avail) {
					if (old_code < 0) {
						break;
					}
					stack[sp++] = first[old_code];
					c           = old_code;
				}
				while (c >= clear && sp < 4096) {
					stack[sp++] = suffix[c];
					c           = prefix[c];
				}
				if (sp < 4096) {
					stack[sp++] = suffix[c];
				}
				if (old_code >= 0 && avail < 4096) {
					prefix[avail] = (uint16_t)old_code;
					suffix[avail] = first[c];
					first[avail]  = first[old_code];
					if ((++avail & code_mask) == 0 && avail < 4096) {
						code_mask = (1 << ++code_size) - 1;
					}
				}
				old_code = code;
				while (sp > 0 && y < fh) {
					uint8_t idx = stack[--sp];
					int     px = fx + x, py = fy + dy;
					if (idx != trans && px >= 0 && px < w && py >= 0 && py < h) {
						uint8_t *d = out + ((size_t)py * (size_t)w + (size_t)px) * 4;
						d[0]       = pal[idx * 3 + 0];
						d[1]       = pal[idx * 3 + 1];
						d[2]       = pal[idx * 3 + 2];
						d[3]       = 255;
					}
					if (++x == fw) {
						x = 0;
						++y;
						if (flags & 0x40) {
							dy += gs[pass];
							while (dy >= fh && pass < 3) {
								dy = gy[++pass];
							}
						}
						else {
							++dy;
						}
					}
				}
			}
			*out_px = out;
			return true;
		}
		else {
			break;
		}
	}
	return false;
}

// --- TGA ---

static inline void tga_read_px(uint8_t dst[4], const uint8_t *p, int bpp, bool is_gray) {
	if (bpp == 8 || (bpp == 16 && is_gray)) {
		dst[0] = dst[1] = dst[2] = p[0];
		dst[3]                   = bpp == 16 ? p[1] : 255;
	}
	else if (bpp == 15 || bpp == 16) {
		uint16_t v = img_u16le(p);
		dst[0]     = (uint8_t)(((v >> 10) & 31) * 255 / 31);
		dst[1]     = (uint8_t)(((v >> 5) & 31) * 255 / 31);
		dst[2]     = (uint8_t)((v & 31) * 255 / 31);
		dst[3]     = 255;
	}
	else {
		dst[0] = p[2];
		dst[1] = p[1];
		dst[2] = p[0];
		dst[3] = bpp == 32 ? p[3] : 255;
	}
}

static bool tga_parse(const uint8_t *data, int len, bool info_only, uint8_t **out_px, int *out_w, int *out_h, int *out_comp) {
	if (len < 18) {
		return false;
	}
	int id_len = data[0], cmap_type = data[1], img_type = data[2], cmap_len = img_u16le(data + 5), cmap_bpp = data[7];
	int w = img_u16le(data + 12), h = img_u16le(data + 14), bpp = data[16], desc = data[17];
	if (cmap_type > 1 || (img_type != 1 && img_type != 2 && img_type != 3 && img_type != 9 && img_type != 10 && img_type != 11)) {
		return false;
	}
	bool is_cmap = (img_type == 1 || img_type == 9), is_gray = (img_type == 3 || img_type == 11), is_rle = (img_type >= 9);
	if ((is_cmap && (cmap_type != 1 || bpp != 8 || cmap_len == 0 || (cmap_bpp != 15 && cmap_bpp != 16 && cmap_bpp != 24 && cmap_bpp != 32))) ||
	    (is_gray && bpp != 8 && bpp != 16) || (!is_cmap && !is_gray && bpp != 15 && bpp != 16 && bpp != 24 && bpp != 32) || !img_check_dims(w, h, 4)) {
		return false;
	}
	int eff_bpp = is_cmap ? cmap_bpp : bpp;
	img_set_meta(w, h, is_gray ? (bpp == 16 ? 2 : 1) : (eff_bpp == 32 ? 4 : 3), out_w, out_h, out_comp);
	if (info_only) {
		return true;
	}

	const uint8_t *ip = data + 18 + id_len, *ie = data + len, *cmap = ip;
	int            cmap_bpe = (cmap_bpp + 7) >> 3;
	if (ip > ie || (cmap_type == 1 && (ip += (size_t)cmap_len * (size_t)cmap_bpe) > ie)) {
		return false;
	}

	uint8_t *out = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
	if (!out) {
		return false;
	}
	int     bpe = (bpp + 7) >> 3, rle_cnt = 0;
	bool    top = (desc & 0x20) != 0, hflip = (desc & 0x10) != 0, rle_rep = false;
	uint8_t px[4] = {0, 0, 0, 255};
	for (int y = 0; y < h; ++y) {
		uint8_t *row = out + (size_t)(top ? y : (h - 1 - y)) * (size_t)w * 4;
		for (int x = 0; x < w; ++x) {
			bool need_read = true;
			if (is_rle) {
				if (rle_cnt == 0) {
					if (ip >= ie) {
						free(out);
						return false;
					}
					uint8_t hdr = *ip++;
					rle_rep     = (hdr & 0x80) != 0;
					rle_cnt     = (hdr & 0x7f) + 1;
				}
				else if (rle_rep) {
					need_read = false;
				}
				--rle_cnt;
			}
			if (need_read) {
				if (ip + bpe > ie) {
					free(out);
					return false;
				}
				if (is_cmap) {
					if (*ip < cmap_len) {
						tga_read_px(px, cmap + (size_t)(*ip) * (size_t)cmap_bpe, cmap_bpp, false);
					}
				}
				else {
					tga_read_px(px, ip, bpp, is_gray);
				}
				ip += bpe;
			}
			memcpy(row + (size_t)(hflip ? (w - 1 - x) : x) * 4, px, 4);
		}
	}
	*out_px = out;
	return true;
}

// --- Public API ---

bool iron_image_info(const uint8_t *data, int len, int *w, int *h, int *comp) {
	if (!data || len <= 0) {
		return false;
	}
	return png_parse(data, len, true, NULL, w, h, comp) || jpg_parse(data, len, true, NULL, w, h, comp) || bmp_parse(data, len, true, NULL, w, h, comp) ||
	       gif_parse(data, len, true, NULL, w, h, comp) || hdr_parse(data, len, true, NULL, w, h, comp) || tga_parse(data, len, true, NULL, w, h, comp);
}

uint8_t *iron_image_load(const uint8_t *data, int len, int *w, int *h, int *comp) {
	if (!data || len <= 0) {
		return NULL;
	}
	uint8_t *px = NULL;
	if (png_parse(data, len, false, &px, w, h, comp) || jpg_parse(data, len, false, &px, w, h, comp) || bmp_parse(data, len, false, &px, w, h, comp) ||
	    gif_parse(data, len, false, &px, w, h, comp)) {
		return px;
	}
	if (iron_image_is_hdr(data, len)) {
		int    iw = 0, ih = 0;
		float *fpx = NULL;
		if (!hdr_parse(data, len, false, &fpx, &iw, &ih, comp)) {
			return NULL;
		}
		size_t   n = (size_t)iw * (size_t)ih;
		uint8_t *u = (uint8_t *)malloc(n * 4);
		if (u) {
			for (size_t i = 0; i < n; ++i) {
				for (int c = 0; c < 3; ++c) {
					float v      = fpx[i * 4 + c];
					u[i * 4 + c] = img_clamp8((int)(v > 0.0f ? powf(v, 1.0f / 2.2f) * 255.0f + 0.5f : 0.0f));
				}
				u[i * 4 + 3] = 255;
			}
		}
		free(fpx);
		img_set_meta(iw, ih, 0, w, h, NULL);
		return u;
	}
	return tga_parse(data, len, false, &px, w, h, comp) ? px : NULL;
}

float *iron_image_loadf(const uint8_t *data, int len, int *w, int *h, int *comp) {
	if (!data || len <= 0) {
		return NULL;
	}
	float *fpx = NULL;
	if (hdr_parse(data, len, false, &fpx, w, h, comp)) {
		return fpx;
	}
	int      iw = 0, ih = 0;
	uint8_t *px = iron_image_load(data, len, &iw, &ih, comp);
	if (!px) {
		return NULL;
	}
	size_t n = (size_t)iw * (size_t)ih;
	fpx      = (float *)malloc(n * 4 * sizeof(float));
	if (fpx) {
		for (size_t i = 0; i < n; ++i) {
			fpx[i * 4 + 0] = powf(px[i * 4 + 0] / 255.0f, 2.2f);
			fpx[i * 4 + 1] = powf(px[i * 4 + 1] / 255.0f, 2.2f);
			fpx[i * 4 + 2] = powf(px[i * 4 + 2] / 255.0f, 2.2f);
			fpx[i * 4 + 3] = px[i * 4 + 3] / 255.0f;
		}
	}
	free(px);
	img_set_meta(iw, ih, 0, w, h, NULL);
	return fpx;
}
