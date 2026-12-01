#ifndef IRON_OGG_H
#define IRON_OGG_H

#include <stdint.h>

typedef struct iron_ogg iron_ogg_t;

iron_ogg_t  *iron_ogg_open_memory(const uint8_t *data, int len);
void         iron_ogg_close(iron_ogg_t *f);
int          iron_ogg_channels(iron_ogg_t *f);
int          iron_ogg_sample_rate(iron_ogg_t *f);
unsigned int iron_ogg_stream_length_in_samples(iron_ogg_t *f);
float        iron_ogg_stream_length_in_seconds(iron_ogg_t *f);
int          iron_ogg_get_sample_offset(iron_ogg_t *f);
void         iron_ogg_seek_start(iron_ogg_t *f);
int          iron_ogg_get_samples_float(iron_ogg_t *f, int channels, float **buffer, int num_samples);
int          iron_ogg_decode_memory(const uint8_t *mem, int len, int *channels, int *sample_rate, short **output);

#endif

#if !defined(IRON_OGG_HEADER_ONLY) && defined(IRON_AUDIO)

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define OGG_PI        3.14159265358979323846
#define OGG_FAST_BITS 10

typedef struct {
	const uint8_t *p, *end;
	uint64_t       acc;
	int            valid, eof;
} ogg_br_t;

typedef struct {
	uint32_t code, sym_len;
} ogg_slow_t;

typedef struct {
	uint32_t    entries, fast_mask;
	uint16_t    dim;
	uint8_t     lookup_type;
	int16_t    *fast;
	ogg_slow_t *slow;
	int         slow_count;
	float      *vq;
} ogg_codebook_t;

typedef struct {
	uint8_t  partitions, multiplier, values;
	uint8_t  part_class[32], class_dim[16], class_sub[16], class_master[16];
	int16_t  subclass_books[16][8];
	uint16_t x_list[258];
	uint8_t  sorted[258], low_nb[258], high_nb[258];
} ogg_floor1_t;

typedef struct {
	uint16_t type;
	uint32_t begin, end, part_size;
	uint8_t  classifications, classbook, classwords;
	int16_t  books[64][8];
	uint8_t *classdata;
} ogg_residue_t;

typedef struct {
	uint8_t  submaps, coupling_steps;
	uint8_t  submap_floor[16], submap_residue[16];
	uint8_t *mux, *mag, *ang;
} ogg_mapping_t;

typedef struct {
	uint8_t blockflag, mapping;
} ogg_mode_t;

typedef struct {
	int       n, log2_m;
	float    *tw_re, *tw_im, *fft_tw, *window;
	uint16_t *bitrev;
} ogg_imdct_t;

struct iron_ogg {
	const uint8_t *data;
	int            data_len, pos, first_audio_pos;
	uint32_t       serial;
	uint8_t        segs[255];
	int            seg_count, seg_idx, last_pkt_seg, page_data_pos;
	uint8_t        page_flags;
	int64_t        page_granule;
	uint8_t       *pkt_buf;
	int            pkt_cap;

	int             channels, sample_rate, blocksize[2], mode_bits;
	int             codebook_count, floor_count, residue_count, mapping_count, mode_count;
	ogg_codebook_t *codebooks;
	ogg_floor1_t   *floors;
	ogg_residue_t  *residues;
	ogg_mapping_t  *mappings;
	ogg_mode_t      modes[64];
	ogg_imdct_t     imdct[2];
	float           inv_db[256];

	float   **chan_buf, **prev_win;
	int16_t  *final_y;
	float    *fft_re, *fft_im;
	uint8_t **cls_buf;
	int       cls_cap;

	int      prev_len, out_start, out_end, total_valid;
	int64_t  sample_offset;
	uint32_t total_samples;
};

static uint32_t read_u32le(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int64_t read_i64le(const uint8_t *p) {
	return (int64_t)((uint64_t)read_u32le(p) | ((uint64_t)read_u32le(p + 4) << 32));
}

static int ogg_ilog(int32_t n) {
	int r = 0;
	for (; n > 0; n >>= 1) {
		++r;
	}
	return r;
}

static uint32_t bit_reverse32(uint32_t n) {
	n = ((n & 0xAAAAAAAAu) >> 1) | ((n & 0x55555555u) << 1);
	n = ((n & 0xCCCCCCCCu) >> 2) | ((n & 0x33333333u) << 2);
	n = ((n & 0xF0F0F0F0u) >> 4) | ((n & 0x0F0F0F0Fu) << 4);
	n = ((n & 0xFF00FF00u) >> 8) | ((n & 0x00FF00FFu) << 8);
	return (n >> 16) | (n << 16);
}

static float float32_unpack(uint32_t x) {
	double m = (double)(x & 0x1fffffu);
	return (float)ldexp((x & 0x80000000u) ? -m : m, (int)((x & 0x7fe00000u) >> 21) - 788);
}

static int lookup1_values(uint32_t entries, uint32_t dim) {
	int r = (int)floor(pow((double)entries, 1.0 / (double)dim));
	for (uint64_t p = 1;; ++r, p = 1) {
		for (uint32_t i = 0; i < dim && p <= entries; ++i) {
			p *= (uint64_t)(r + 1);
		}
		if (p > entries) {
			break;
		}
	}
	for (uint64_t p = 1; r > 0; --r, p = 1) {
		for (uint32_t i = 0; i < dim && p <= entries; ++i) {
			p *= (uint64_t)r;
		}
		if (p <= entries) {
			break;
		}
	}
	return r;
}

// Bitreader

static inline uint64_t load_u64le(const uint8_t *p) {
	uint64_t v;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	v = (uint64_t)read_u32le(p) | ((uint64_t)read_u32le(p + 4) << 32);
#else
	memcpy(&v, p, 8);
#endif
	return v;
}

#if defined(__GNUC__) || defined(__clang__)
#define OGG_NOINLINE __attribute__((noinline))
#else
#define OGG_NOINLINE
#endif

static OGG_NOINLINE uint32_t br_bits(ogg_br_t *b, int n) {
	while (b->valid < n && b->p < b->end) {
		b->acc |= (uint64_t)(*b->p++) << b->valid;
		b->valid += 8;
	}
	if (b->valid < n) {
		b->eof   = 1;
		b->valid = 0;
		b->acc   = 0;
		return 0;
	}
	uint32_t r = (uint32_t)(b->acc & ((1ULL << n) - 1ULL));
	b->acc >>= n;
	b->valid -= n;
	return r;
}

static int br_huff_slow(ogg_br_t *b, const ogg_codebook_t *cb) {
	while (b->valid <= 56 && b->p < b->end) {
		b->acc |= (uint64_t)(*b->p++) << b->valid;
		b->valid += 8;
	}
	if (cb->slow_count == 0) {
		b->eof = 1;
		return -1;
	}
	uint32_t rev = bit_reverse32((uint32_t)b->acc);
	int      lo = 0, hi = cb->slow_count;
	while (hi - lo > 1) {
		int mid = lo + ((hi - lo) >> 1);
		if (cb->slow[mid].code <= rev) {
			lo = mid;
		}
		else {
			hi = mid;
		}
	}
	uint32_t sl  = cb->slow[lo].sym_len;
	int      len = (int)(sl & 31u) + 1;
	if (b->valid < len || ((rev ^ cb->slow[lo].code) & ((~0u) << (32 - len)))) {
		b->eof = 1;
		return -1;
	}
	b->acc >>= len;
	b->valid -= len;
	return (int)(sl >> 5);
}

#define BR_REFILL_LOCALS(acc, valid, p, end)            \
	do {                                                \
		if ((p) + 8 <= (end)) {                         \
			(acc) |= load_u64le(p) << (valid);          \
			int _adv = (63 - (valid)) >> 3;             \
			(p) += _adv;                                \
			(valid) += _adv << 3;                       \
		}                                               \
		else {                                          \
			while ((valid) <= 56 && (p) < (end)) {      \
				(acc) |= (uint64_t)(*(p)++) << (valid); \
				(valid) += 8;                           \
			}                                           \
		}                                               \
	} while (0)

#define BR_HUFF_LOCALS(out_sym, br, cb, bacc, vbits, ptr, bend) \
	do {                                                        \
		if ((vbits) < OGG_FAST_BITS) {                          \
			BR_REFILL_LOCALS(bacc, vbits, ptr, bend);           \
		}                                                       \
		int16_t _h = (cb)->fast[(bacc) & (cb)->fast_mask];      \
		if (_h >= 0) {                                          \
			int _l = _h & 15;                                   \
			(vbits) -= _l;                                      \
			if ((vbits) < 0) {                                  \
				(vbits)   = 0;                                  \
				(br)->eof = 1;                                  \
				(out_sym) = -1;                                 \
			}                                                   \
			else {                                              \
				(bacc) >>= _l;                                  \
				(out_sym) = _h >> 4;                            \
			}                                                   \
		}                                                       \
		else {                                                  \
			(br)->acc   = (bacc);                               \
			(br)->valid = (vbits);                              \
			(br)->p     = (ptr);                                \
			(out_sym)   = br_huff_slow((br), (cb));             \
			(bacc)      = (br)->acc;                            \
			(vbits)     = (br)->valid;                          \
			(ptr)       = (br)->p;                              \
		}                                                       \
	} while (0)

static int br_huff(ogg_br_t *b, const ogg_codebook_t *cb) {
	uint64_t       acc = b->acc;
	int            val = b->valid, sym;
	const uint8_t *p = b->p, *end = b->end;
	BR_HUFF_LOCALS(sym, b, cb, acc, val, p, end);
	b->acc   = acc;
	b->valid = val;
	b->p     = p;
	return sym;
}

// Ogg framing

static int ogg_next_page(iron_ogg_t *f) {
	while (f->pos + 27 <= f->data_len) {
		const uint8_t *p = f->data + f->pos;
		if (p[0] != 'O' || p[1] != 'g' || p[2] != 'g' || p[3] != 'S') {
			++f->pos;
			continue;
		}
		int seg_count = p[26];
		if (f->pos + 27 + seg_count > f->data_len) {
			return 0;
		}
		int payload = 0, last_pk = -1;
		for (int i = 0; i < seg_count; ++i) {
			payload += p[27 + i];
			if (p[27 + i] < 255) {
				last_pk = i;
			}
		}
		int dpos = f->pos + 27 + seg_count;
		if (dpos + payload > f->data_len) {
			return 0;
		}
		uint32_t serial = read_u32le(p + 14);
		f->pos          = dpos + payload;
		if (f->serial == 0) {
			f->serial = serial;
		}
		else if (serial != f->serial) {
			continue;
		}
		else if (p[5] & 2) {
			return 0;
		}
		f->page_flags    = p[5];
		f->page_granule  = read_i64le(p + 6);
		f->seg_count     = seg_count;
		f->seg_idx       = 0;
		f->last_pkt_seg  = last_pk;
		f->page_data_pos = dpos;
		memcpy(f->segs, p + 27, (size_t)seg_count);
		return 1;
	}
	return 0;
}

static int ogg_next_packet(iron_ogg_t *f, const uint8_t **out_ptr, int *out_len, int *last_on_page) {
	while (f->seg_idx >= f->seg_count) {
		if (!ogg_next_page(f)) {
			return 0;
		}
		if (f->page_flags & 1) {
			while (f->seg_idx < f->seg_count) {
				int s = f->segs[f->seg_idx++];
				f->page_data_pos += s;
				if (s < 255) {
					break;
				}
			}
		}
	}

	int total = 0, cont = 0;
	for (;;) {
		int start = f->page_data_pos, plen = 0, done = 0, end_seg = -1;
		while (f->seg_idx < f->seg_count) {
			end_seg = f->seg_idx;
			int s   = f->segs[f->seg_idx++];
			plen += s;
			f->page_data_pos += s;
			if (s < 255) {
				done = 1;
				break;
			}
		}
		if (done && !cont) {
			*out_ptr      = f->data + start;
			*out_len      = plen;
			*last_on_page = (end_seg == f->last_pkt_seg);
			return 1;
		}
		cont = 1;
		if (total + plen > f->pkt_cap) {
			int      nc = (total + plen) * 2 + 4096;
			uint8_t *nb = (uint8_t *)realloc(f->pkt_buf, (size_t)nc);
			if (!nb) {
				return 0;
			}
			f->pkt_buf = nb;
			f->pkt_cap = nc;
		}
		memcpy(f->pkt_buf + total, f->data + start, (size_t)plen);
		total += plen;
		if (done) {
			*out_ptr      = f->pkt_buf;
			*out_len      = total;
			*last_on_page = (end_seg == f->last_pkt_seg);
			return 1;
		}
		if (!ogg_next_page(f) || !(f->page_flags & 1)) {
			return 0;
		}
	}
}

// IMDCT via N/4-point split-array Radix-4/Radix-2 DIT FFT

static int imdct_init(ogg_imdct_t *im, int n) {
	int m = n >> 2, log2_m = ogg_ilog(m) - 1, n2 = n >> 1;
	im->n      = n;
	im->log2_m = log2_m;
	im->tw_re  = (float *)malloc((size_t)m * sizeof(float));
	im->tw_im  = (float *)malloc((size_t)m * sizeof(float));
	im->bitrev = (uint16_t *)malloc((size_t)m * sizeof(uint16_t));
	im->window = (float *)malloc((size_t)n2 * sizeof(float));
	if (!im->tw_re || !im->tw_im || !im->bitrev || !im->window) {
		return 0;
	}
	for (int k = 0; k < m; ++k) {
		double ang    = (2.0 * OGG_PI * (k + 0.125)) / (double)n;
		im->tw_re[k]  = (float)cos(ang);
		im->tw_im[k]  = (float)sin(ang);
		im->bitrev[k] = (uint16_t)(bit_reverse32((uint32_t)k) >> (32 - log2_m));
	}
	int tw_count = 0;
	for (int s = (log2_m & 1) ? 2 : 1; s < m; s <<= 2) {
		if (s > 1) {
			tw_count += s * 6;
		}
	}
	im->fft_tw = tw_count ? (float *)malloc((size_t)tw_count * sizeof(float)) : NULL;
	if (tw_count && !im->fft_tw) {
		return 0;
	}
	float *twp = im->fft_tw;
	for (int s = (log2_m & 1) ? 2 : 1; s < m; s <<= 2) {
		if (s > 1) {
			for (int k = 0; k < s; ++k) {
				double a       = -2.0 * OGG_PI * k / (double)(s << 2);
				twp[k]         = (float)cos(a);
				twp[s + k]     = (float)sin(a);
				twp[2 * s + k] = (float)cos(2.0 * a);
				twp[3 * s + k] = (float)sin(2.0 * a);
				twp[4 * s + k] = (float)cos(3.0 * a);
				twp[5 * s + k] = (float)sin(3.0 * a);
			}
			twp += s * 6;
		}
	}
	for (int i = 0; i < n2; ++i) {
		double s      = sin(((double)i + 0.5) / (double)n2 * (0.5 * OGG_PI));
		im->window[i] = (float)sin(0.5 * OGG_PI * s * s);
	}
	return 1;
}

static void r4_butterfly(float *restrict r0, float *restrict r1, float *restrict r2, float *restrict r3, float *restrict i0, float *restrict i1,
                         float *restrict i2, float *restrict i3, const float *restrict tw, int s) {
	const float *restrict w1r = tw, *restrict w1i = tw + s;
	const float *restrict w2r = tw + 2 * s, *restrict w2i = tw + 3 * s;
	const float *restrict w3r = tw + 4 * s, *restrict w3i = tw + 5 * s;
	for (int k = 0; k < s; ++k) {
		float x0r = r0[k], x0i = i0[k], a1r = r1[k], a1i = i1[k], a2r = r2[k], a2i = i2[k], a3r = r3[k], a3i = i3[k];
		float x1r = a1r * w2r[k] - a1i * w2i[k], x1i = a1r * w2i[k] + a1i * w2r[k];
		float x2r = a2r * w1r[k] - a2i * w1i[k], x2i = a2r * w1i[k] + a2i * w1r[k];
		float x3r = a3r * w3r[k] - a3i * w3i[k], x3i = a3r * w3i[k] + a3i * w3r[k];
		float t0r = x0r + x1r, t0i = x0i + x1i, t1r = x0r - x1r, t1i = x0i - x1i;
		float t2r = x2r + x3r, t2i = x2i + x3i, t3r = x2r - x3r, t3i = x2i - x3i;
		r0[k] = t0r + t2r;
		i0[k] = t0i + t2i;
		r2[k] = t0r - t2r;
		i2[k] = t0i - t2i;
		r1[k] = t1r + t3i;
		i1[k] = t1i - t3r;
		r3[k] = t1r - t3i;
		i3[k] = t1i + t3r;
	}
}

static void imdct_run(const ogg_imdct_t *im, float *restrict buf, float *restrict re, float *restrict im_b) {
	int             n = im->n, n2 = n >> 1, n4 = n >> 2, n3_4 = n - n4, m = n4;
	const float    *tw_re = im->tw_re, *tw_im = im->tw_im;
	const uint16_t *bitrev = im->bitrev;

	for (int k = 0; k < m; ++k) {
		float    a = buf[2 * k], b = buf[n2 - 1 - 2 * k], c = tw_re[k], sn = tw_im[k];
		uint16_t r = bitrev[k];
		re[r]      = a * c + b * sn;
		im_b[r]    = b * c - a * sn;
	}

	int s;
	if (im->log2_m & 1) {
		for (int i = 0; i < m; i += 2) {
			float r0 = re[i], r1 = re[i + 1], i0 = im_b[i], i1 = im_b[i + 1];
			re[i]       = r0 + r1;
			re[i + 1]   = r0 - r1;
			im_b[i]     = i0 + i1;
			im_b[i + 1] = i0 - i1;
		}
		s = 2;
	}
	else {
		for (int i = 0; i < m; i += 4) {
			float r0 = re[i], r1 = re[i + 1], r2 = re[i + 2], r3 = re[i + 3];
			float i0 = im_b[i], i1 = im_b[i + 1], i2 = im_b[i + 2], i3 = im_b[i + 3];
			float t0r = r0 + r1, t0i = i0 + i1, t1r = r0 - r1, t1i = i0 - i1;
			float t2r = r2 + r3, t2i = i2 + i3, t3r = r2 - r3, t3i = i2 - i3;
			re[i]       = t0r + t2r;
			im_b[i]     = t0i + t2i;
			re[i + 2]   = t0r - t2r;
			im_b[i + 2] = t0i - t2i;
			re[i + 1]   = t1r + t3i;
			im_b[i + 1] = t1i - t3r;
			re[i + 3]   = t1r - t3i;
			im_b[i + 3] = t1i + t3r;
		}
		s = 4;
	}

	const float *twp = im->fft_tw;
	for (; s < m; s <<= 2) {
		for (int base = 0; base < m; base += s << 2) {
			r4_butterfly(re + base, re + base + s, re + base + 2 * s, re + base + 3 * s, im_b + base, im_b + base + s, im_b + base + 2 * s, im_b + base + 3 * s,
			             twp, s);
		}
		twp += s * 6;
	}

	int m2 = m >> 1;
	for (int j = 0; j < m2; ++j) {
		float u = re[j] * tw_re[j] + im_b[j] * tw_im[j];
		float v = im_b[j] * tw_re[j] - re[j] * tw_im[j];
		int   k = j << 1, p = n4 - 1 - k;
		buf[n3_4 + k] = buf[n3_4 - 1 - k] = -u;
		buf[p]                            = -v;
		buf[n2 - 1 - p]                   = v;
	}
	for (int j = 0; j < m2; ++j) {
		int   idx = j + m2;
		float u   = re[idx] * tw_re[idx] + im_b[idx] * tw_im[idx];
		float v   = im_b[idx] * tw_re[idx] - re[idx] * tw_im[idx];
		int   k = j << 1, p = n4 - 1 - k;
		buf[k]          = u;
		buf[n2 - 1 - k] = -u;
		buf[n3_4 + p] = buf[n3_4 - 1 - p] = v;
	}
}

// Setup header parsing

static int slow_cmp(const void *a, const void *b) {
	uint32_t ca = ((const ogg_slow_t *)a)->code, cb = ((const ogg_slow_t *)b)->code;
	return ca < cb ? -1 : (ca > cb ? 1 : 0);
}

typedef struct {
	uint16_t x;
	uint8_t  id;
} ogg_pt_t;

static int pt_cmp(const void *a, const void *b) {
	return (int)((const ogg_pt_t *)a)->x - (int)((const ogg_pt_t *)b)->x;
}

static int parse_codebook(ogg_br_t *b, ogg_codebook_t *cb) {
	uint8_t  *lengths = NULL;
	uint16_t *mults   = NULL;
	if (br_bits(b, 24) != 0x564342u) {
		return 0;
	}
	cb->dim     = (uint16_t)br_bits(b, 16);
	cb->entries = br_bits(b, 24);
	if (b->eof || (cb->dim == 0 && cb->entries != 0)) {
		return 0;
	}
	if (cb->entries && !(lengths = (uint8_t *)malloc(cb->entries))) {
		return 0;
	}

	if (br_bits(b, 1)) {
		int cur_len = (int)br_bits(b, 5) + 1;
		for (uint32_t i = 0; i < cb->entries;) {
			uint32_t n = br_bits(b, ogg_ilog((int32_t)(cb->entries - i)));
			if (b->eof || cur_len > 32 || i + n > cb->entries) {
				goto fail;
			}
			memset(lengths + i, cur_len++, n);
			i += n;
		}
	}
	else {
		int sparse = (int)br_bits(b, 1);
		for (uint32_t i = 0; i < cb->entries; ++i) {
			lengths[i] = (!sparse || br_bits(b, 1)) ? (uint8_t)(br_bits(b, 5) + 1) : 0;
		}
		if (b->eof) {
			goto fail;
		}
	}

	cb->lookup_type = (uint8_t)br_bits(b, 4);
	if (b->eof || cb->lookup_type > 2) {
		goto fail;
	}

	uint32_t used    = 0;
	int      max_len = 0, slow_cap = 0;
	for (uint32_t i = 0; i < cb->entries; ++i) {
		int L = lengths[i];
		if (L > 0) {
			uint32_t sym = cb->lookup_type > 0 ? used : i;
			++used;
			if (L > max_len) {
				max_len = L;
			}
			if (L > OGG_FAST_BITS || sym >= 2048u) {
				++slow_cap;
			}
		}
	}

	float    min_val = 0.0f, delta_val = 0.0f;
	int      seq_p = 0;
	uint32_t lvals = 0;
	if (cb->lookup_type > 0) {
		min_val      = float32_unpack(br_bits(b, 32));
		delta_val    = float32_unpack(br_bits(b, 32));
		int val_bits = (int)br_bits(b, 4) + 1;
		seq_p        = (int)br_bits(b, 1);
		lvals        = (cb->lookup_type == 1) ? (uint32_t)lookup1_values(cb->entries, cb->dim) : (cb->entries * cb->dim);
		if (b->eof || lvals == 0 || !(mults = (uint16_t *)malloc((size_t)lvals * sizeof(uint16_t)))) {
			goto fail;
		}
		for (uint32_t i = 0; i < lvals; ++i) {
			mults[i] = (uint16_t)br_bits(b, val_bits);
		}
		if (b->eof || (used > 0 && !(cb->vq = (float *)malloc((size_t)used * cb->dim * sizeof(float))))) {
			goto fail;
		}
	}

	int fast_size = 1 << (max_len == 0 ? 1 : (max_len < OGG_FAST_BITS ? max_len : OGG_FAST_BITS));
	cb->fast_mask = (uint32_t)(fast_size - 1);
	if (!(cb->fast = (int16_t *)malloc((size_t)fast_size * sizeof(int16_t)))) {
		goto fail;
	}
	memset(cb->fast, -1, (size_t)fast_size * sizeof(int16_t));
	if (slow_cap > 0 && !(cb->slow = (ogg_slow_t *)malloc((size_t)slow_cap * sizeof(ogg_slow_t)))) {
		goto fail;
	}

	uint32_t avail[33] = {0}, dense = 0;
	int      first = 1, slow_idx = 0;
	for (uint32_t i = 0; i < cb->entries; ++i) {
		int L = lengths[i];
		if (L == 0) {
			continue;
		}
		uint32_t res;
		if (first) {
			res = 0;
			for (int y = 1; y <= L; ++y) {
				avail[y] = 1u << (32 - y);
			}
			first = 0;
		}
		else {
			int z = L;
			while (z > 0 && !avail[z]) {
				--z;
			}
			if (z == 0) {
				goto fail;
			}
			res      = avail[z];
			avail[z] = 0;
			for (int y = L; y > z; --y) {
				avail[y] = res + (1u << (32 - y));
			}
		}

		uint32_t sym = cb->lookup_type > 0 ? dense : i;
		if (L <= OGG_FAST_BITS && sym < 2048u) {
			int16_t entry = (int16_t)((sym << 4) | (uint32_t)L);
			for (uint32_t z = bit_reverse32(res); z < (uint32_t)fast_size; z += (1u << L)) {
				cb->fast[z] = entry;
			}
		}
		else {
			cb->slow[slow_idx].code    = res;
			cb->slow[slow_idx].sym_len = (sym << 5) | (uint32_t)(L - 1);
			++slow_idx;
		}

		if (cb->lookup_type > 0) {
			float   *dst = cb->vq + (size_t)dense * cb->dim, last = 0.0f;
			uint32_t div = 1;
			for (int k = 0; k < cb->dim; ++k) {
				uint32_t off = (cb->lookup_type == 1) ? ((i / div) % lvals) : (i * cb->dim + (uint32_t)k);
				float    val = (float)mults[off] * delta_val + min_val + last;
				dst[k]       = val;
				if (seq_p) {
					last = val;
				}
				if (cb->lookup_type == 1 && k + 1 < cb->dim) {
					div *= lvals;
				}
			}
		}
		++dense;
	}

	cb->slow_count = slow_idx;
	if (slow_idx > 1) {
		qsort(cb->slow, (size_t)slow_idx, sizeof(ogg_slow_t), slow_cmp);
	}
	free(mults);
	free(lengths);
	return 1;
fail:
	free(mults);
	free(lengths);
	return 0;
}

static int parse_setup(iron_ogg_t *f, const uint8_t *pkt, int len) {
	if (len < 7 || pkt[0] != 5 || memcmp(pkt + 1, "vorbis", 6) != 0) {
		return 0;
	}
	ogg_br_t br = {pkt + 7, pkt + len, 0, 0, 0};

	f->codebook_count = (int)br_bits(&br, 8) + 1;
	if (!(f->codebooks = (ogg_codebook_t *)calloc((size_t)f->codebook_count, sizeof(ogg_codebook_t)))) {
		return 0;
	}
	for (int i = 0; i < f->codebook_count; ++i) {
		if (!parse_codebook(&br, &f->codebooks[i])) {
			return 0;
		}
	}

	for (int i = 0, tc = (int)br_bits(&br, 6) + 1; i < tc; ++i) {
		if (br_bits(&br, 16) != 0) {
			return 0;
		}
	}

	f->floor_count = (int)br_bits(&br, 6) + 1;
	if (!(f->floors = (ogg_floor1_t *)calloc((size_t)f->floor_count, sizeof(ogg_floor1_t)))) {
		return 0;
	}
	for (int i = 0; i < f->floor_count; ++i) {
		if (br_bits(&br, 16) != 1) {
			return 0;
		}
		ogg_floor1_t *g         = &f->floors[i];
		int           max_class = -1;
		g->partitions           = (uint8_t)br_bits(&br, 5);
		for (int j = 0; j < g->partitions; ++j) {
			g->part_class[j] = (uint8_t)br_bits(&br, 4);
			if (g->part_class[j] > max_class) {
				max_class = g->part_class[j];
			}
		}
		for (int j = 0; j <= max_class; ++j) {
			g->class_dim[j] = (uint8_t)(br_bits(&br, 3) + 1);
			g->class_sub[j] = (uint8_t)br_bits(&br, 2);
			if (g->class_sub[j] && (g->class_master[j] = (uint8_t)br_bits(&br, 8)) >= f->codebook_count) {
				return 0;
			}
			for (int k = 0; k < (1 << g->class_sub[j]); ++k) {
				int bk = (int)br_bits(&br, 8) - 1;
				if (bk >= f->codebook_count) {
					return 0;
				}
				g->subclass_books[j][k] = (int16_t)bk;
			}
		}
		g->multiplier = (uint8_t)(br_bits(&br, 2) + 1);
		int rbits = (int)br_bits(&br, 4), vals = 2;
		g->x_list[0] = 0;
		g->x_list[1] = (uint16_t)(1u << rbits);
		for (int j = 0; j < g->partitions; ++j) {
			for (int k = 0; k < g->class_dim[g->part_class[j]]; ++k) {
				if (vals >= 258) {
					return 0;
				}
				g->x_list[vals++] = (uint16_t)br_bits(&br, rbits);
			}
		}
		g->values = (uint8_t)vals;
		ogg_pt_t pts[258];
		for (int j = 0; j < vals; ++j) {
			pts[j].x  = g->x_list[j];
			pts[j].id = (uint8_t)j;
		}
		qsort(pts, (size_t)vals, sizeof(ogg_pt_t), pt_cmp);
		for (int j = 0; j < vals; ++j) {
			if (j + 1 < vals && pts[j].x == pts[j + 1].x) {
				return 0;
			}
			g->sorted[j] = pts[j].id;
		}
		for (int j = 2; j < vals; ++j) {
			int lo = -1, hi = 65536, li = 0, hi_i = 1;
			for (int k = 0; k < j; ++k) {
				int xk = g->x_list[k];
				if (xk > lo && xk < g->x_list[j]) {
					lo = xk;
					li = k;
				}
				if (xk < hi && xk > g->x_list[j]) {
					hi   = xk;
					hi_i = k;
				}
			}
			g->low_nb[j]  = (uint8_t)li;
			g->high_nb[j] = (uint8_t)hi_i;
		}
	}

	f->residue_count = (int)br_bits(&br, 6) + 1;
	if (!(f->residues = (ogg_residue_t *)calloc((size_t)f->residue_count, sizeof(ogg_residue_t)))) {
		return 0;
	}
	for (int i = 0; i < f->residue_count; ++i) {
		ogg_residue_t *r   = &f->residues[i];
		r->type            = (uint16_t)br_bits(&br, 16);
		r->begin           = br_bits(&br, 24);
		r->end             = br_bits(&br, 24);
		r->part_size       = br_bits(&br, 24) + 1;
		r->classifications = (uint8_t)(br_bits(&br, 6) + 1);
		r->classbook       = (uint8_t)br_bits(&br, 8);
		if (r->type > 2 || r->end < r->begin || r->classbook >= f->codebook_count) {
			return 0;
		}
		uint8_t cascade[64];
		for (int j = 0; j < r->classifications; ++j) {
			uint8_t lo = (uint8_t)br_bits(&br, 3);
			cascade[j] = (uint8_t)((br_bits(&br, 1) ? (br_bits(&br, 5) << 3) : 0) | lo);
		}
		for (int j = 0; j < r->classifications; ++j) {
			for (int k = 0; k < 8; ++k) {
				r->books[j][k] = (cascade[j] & (1u << k)) ? (int16_t)br_bits(&br, 8) : -1;
				if (r->books[j][k] >= f->codebook_count) {
					return 0;
				}
			}
		}
		uint32_t cbe  = f->codebooks[r->classbook].entries;
		int      cw   = f->codebooks[r->classbook].dim;
		r->classwords = (uint8_t)cw;
		if (cw == 0 || cbe == 0 || !(r->classdata = (uint8_t *)malloc((size_t)cbe * (size_t)cw))) {
			return 0;
		}
		for (uint32_t j = 0; j < cbe; ++j) {
			uint32_t tmp = j;
			uint8_t *dst = r->classdata + (size_t)j * (size_t)cw;
			for (int k = cw - 1; k >= 0; --k) {
				dst[k] = (uint8_t)(tmp % r->classifications);
				tmp /= r->classifications;
			}
		}
	}

	f->mapping_count = (int)br_bits(&br, 6) + 1;
	if (!(f->mappings = (ogg_mapping_t *)calloc((size_t)f->mapping_count, sizeof(ogg_mapping_t)))) {
		return 0;
	}
	int ch_bits = ogg_ilog(f->channels - 1);
	for (int i = 0; i < f->mapping_count; ++i) {
		ogg_mapping_t *m = &f->mappings[i];
		if (br_bits(&br, 16) != 0) {
			return 0;
		}
		m->submaps = br_bits(&br, 1) ? (uint8_t)(br_bits(&br, 4) + 1) : 1;
		if (br_bits(&br, 1)) {
			m->coupling_steps = (uint8_t)(br_bits(&br, 8) + 1);
			m->mag            = (uint8_t *)malloc(m->coupling_steps);
			m->ang            = (uint8_t *)malloc(m->coupling_steps);
			if (!m->mag || !m->ang) {
				return 0;
			}
			for (int k = 0; k < m->coupling_steps; ++k) {
				m->mag[k] = (uint8_t)br_bits(&br, ch_bits);
				m->ang[k] = (uint8_t)br_bits(&br, ch_bits);
				if (m->mag[k] >= f->channels || m->ang[k] >= f->channels || m->mag[k] == m->ang[k]) {
					return 0;
				}
			}
		}
		if (br_bits(&br, 2) != 0 || !(m->mux = (uint8_t *)calloc((size_t)f->channels, 1))) {
			return 0;
		}
		if (m->submaps > 1) {
			for (int j = 0; j < f->channels; ++j) {
				if ((m->mux[j] = (uint8_t)br_bits(&br, 4)) >= m->submaps) {
					return 0;
				}
			}
		}
		for (int j = 0; j < m->submaps; ++j) {
			br_bits(&br, 8);
			m->submap_floor[j]   = (uint8_t)br_bits(&br, 8);
			m->submap_residue[j] = (uint8_t)br_bits(&br, 8);
			if (m->submap_floor[j] >= f->floor_count || m->submap_residue[j] >= f->residue_count) {
				return 0;
			}
		}
	}

	f->mode_count = (int)br_bits(&br, 6) + 1;
	f->mode_bits  = ogg_ilog(f->mode_count - 1);
	for (int i = 0; i < f->mode_count; ++i) {
		f->modes[i].blockflag = (uint8_t)br_bits(&br, 1);
		uint32_t wt = br_bits(&br, 16), tt = br_bits(&br, 16);
		f->modes[i].mapping = (uint8_t)br_bits(&br, 8);
		if (wt != 0 || tt != 0 || f->modes[i].mapping >= f->mapping_count) {
			return 0;
		}
	}
	return !br.eof;
}

// Floor 1 line render (exact Vorbis Bresenham, branchless inner loop)

static void apply_floor1(const ogg_floor1_t *g, const int16_t *fy, const float *inv_db, float *restrict out, int n2) {
	int lx = 0, ly = fy[0] * g->multiplier;
	for (int q = 1; q < g->values; ++q) {
		int j = g->sorted[q];
		if (fy[j] < 0) {
			continue;
		}
		int hy = fy[j] * g->multiplier, hx = g->x_list[j];
		int x1 = hx < n2 ? hx : n2;
		if (lx < x1) {
			int dy = hy - ly;
			if (dy == 0) {
				float v = inv_db[ly & 255];
				for (int x = lx; x < x1; ++x) {
					out[x] *= v;
				}
			}
			else {
				int adx = hx - lx, ady = dy < 0 ? -dy : dy;
				int base = ady < adx ? 0 : dy / adx;
				int sy   = dy < 0 ? base - 1 : base + 1;
				ady -= (base < 0 ? -base : base) * adx;
				int err = 0, y = ly;
				out[lx] *= inv_db[y & 255];
				for (int x = lx + 1; x < x1; ++x) {
					err += ady;
					int st = err >= adx;
					err -= st ? adx : 0;
					y += st ? sy : base;
					out[x] *= inv_db[y & 255];
				}
			}
		}
		lx = hx;
		ly = hy;
	}
	if (lx < n2) {
		float v = inv_db[ly & 255];
		for (int j = lx; j < n2; ++j) {
			out[j] *= v;
		}
	}
}

// Residue decode (register-cached bitreader in inner loops)

static void decode_residue(iron_ogg_t *f, ogg_br_t *br, float **out, int ch, int n, int rn, const uint8_t *dnd) {
	const ogg_residue_t  *r     = &f->residues[rn];
	int                   rtype = r->type, cw = r->classwords, psize = (int)r->part_size;
	const ogg_codebook_t *cbook = &f->codebooks[r->classbook];
	uint32_t              asize = (rtype == 2) ? (uint32_t)(n * ch) : (uint32_t)n;
	uint32_t              rbeg  = r->begin < asize ? r->begin : asize;
	uint32_t              rend  = r->end < asize ? r->end : asize;
	if (rend <= rbeg) {
		return;
	}
	int part_read = (int)((rend - rbeg) / (uint32_t)psize);
	int groups    = (part_read + cw - 1) / cw;
	int need_cls  = (rtype == 2 ? 1 : ch) * groups;
	if (need_cls > f->cls_cap) {
		uint8_t **nb = (uint8_t **)realloc(f->cls_buf, (size_t)need_cls * sizeof(uint8_t *));
		if (!nb) {
			return;
		}
		f->cls_buf = nb;
		f->cls_cap = need_cls;
	}
	uint8_t **cls = f->cls_buf;

	if (rtype == 2 && ch != 1) {
		int any = 0;
		for (int j = 0; j < ch; ++j) {
			any |= !dnd[j];
		}
		if (!any) {
			return;
		}
		uint64_t       acc   = br->acc;
		int            valid = br->valid;
		const uint8_t *p     = br->p;
		const uint8_t *end   = br->end;
		for (int pass = 0; pass < 8; ++pass) {
			for (int pcount = 0, cset = 0; pcount < part_read; ++cset) {
				if (pass == 0) {
					br->acc   = acc;
					br->valid = valid;
					br->p     = p;
					int q     = br_huff(br, cbook);
					acc       = br->acc;
					valid     = br->valid;
					p         = br->p;
					if (q < 0) {
						return;
					}
					cls[cset] = r->classdata + (size_t)q * (size_t)cw;
				}
				const uint8_t *cd = cls[cset];
				for (int i = 0; i < cw && pcount < part_read; ++i, ++pcount) {
					int bk = r->books[cd[i]][pass];
					if (bk < 0) {
						continue;
					}
					const ogg_codebook_t *book = &f->codebooks[bk];
					if (book->lookup_type == 0) {
						goto done2;
					}
					int          dim = book->dim, z = (int)rbeg + pcount * psize;
					int          rem = (z + psize > (int)asize) ? ((int)asize - z) : psize;
					const float *vq  = book->vq;
					if (ch == 2 && !(z & 1) && !(dim & 1)) {
						float *p0 = out[0] + (z >> 1), *p1 = out[1] + (z >> 1);
						while (rem > 0) {
							int idx;
							BR_HUFF_LOCALS(idx, br, book, acc, valid, p, end);
							if (idx < 0) {
								goto done2;
							}
							const float *v   = vq + idx * dim;
							int          eff = rem < dim ? rem : dim;
							int          k   = 0;
							for (; k + 1 < eff; k += 2) {
								*p0++ += v[k];
								*p1++ += v[k + 1];
							}
							if (k < eff) {
								*p0++ += v[k];
							}
							rem -= eff;
						}
					}
					else {
						br->acc   = acc;
						br->valid = valid;
						br->p     = p;
						int ci = z % ch, pi = z / ch;
						while (rem > 0) {
							int idx = br_huff(br, book);
							if (idx < 0) {
								return;
							}
							const float *v   = vq + idx * dim;
							int          eff = rem < dim ? rem : dim;
							for (int k = 0; k < eff; ++k) {
								out[ci][pi] += v[k];
								if (++ci == ch) {
									ci = 0;
									++pi;
								}
							}
							rem -= eff;
						}
						acc   = br->acc;
						valid = br->valid;
						p     = br->p;
					}
				}
			}
		}
	done2:
		br->acc   = acc;
		br->valid = valid;
		br->p     = p;
		return;
	}

	uint64_t       acc   = br->acc;
	int            valid = br->valid;
	const uint8_t *p     = br->p;
	const uint8_t *end   = br->end;
	for (int pass = 0; pass < 8; ++pass) {
		for (int pcount = 0, cset = 0; pcount < part_read; ++cset) {
			if (pass == 0) {
				br->acc   = acc;
				br->valid = valid;
				br->p     = p;
				for (int j = 0; j < ch; ++j) {
					if (!dnd[j]) {
						int q = br_huff(br, cbook);
						if (q < 0) {
							return;
						}
						cls[j * groups + cset] = r->classdata + (size_t)q * (size_t)cw;
					}
				}
				acc   = br->acc;
				valid = br->valid;
				p     = br->p;
			}
			for (int i = 0; i < cw && pcount < part_read; ++i, ++pcount) {
				for (int j = 0; j < ch; ++j) {
					if (dnd[j]) {
						continue;
					}
					int bk = r->books[cls[j * groups + cset][i]][pass];
					if (bk < 0) {
						continue;
					}
					const ogg_codebook_t *book = &f->codebooks[bk];
					if (book->lookup_type == 0) {
						goto done;
					}
					int          dim = book->dim, off = (int)rbeg + pcount * psize;
					int          lim  = (off + psize > n) ? (n - off) : psize;
					const float *vq   = book->vq;
					float       *dst  = out[j] + off;
					int          step = (rtype == 0) ? (psize / dim) : 1;
					for (int k = 0; k < (rtype == 0 ? step : lim); k += (rtype == 0 ? 1 : dim)) {
						int idx;
						BR_HUFF_LOCALS(idx, br, book, acc, valid, p, end);
						if (idx < 0) {
							goto done;
						}
						const float *v = vq + idx * dim;
						if (rtype == 0) {
							for (int d = 0; d < dim && k + d * step < lim; ++d) {
								dst[k + d * step] += v[d];
							}
						}
						else {
							int eff = (lim - k) < dim ? (lim - k) : dim;
							for (int d = 0; d < eff; ++d) {
								dst[k + d] += v[d];
							}
						}
					}
				}
			}
		}
	}
done:
	br->acc   = acc;
	br->valid = valid;
	br->p     = p;
}

// Frame decode

static int decode_frame(iron_ogg_t *f) {
	static const int     range_list[4] = {256, 128, 86, 64};
	static const uint8_t range_bits[4] = {8, 7, 7, 6};

	for (;;) {
		const uint8_t *pkt;
		int            pkt_len, last_on_page;
		if (!ogg_next_packet(f, &pkt, &pkt_len, &last_on_page)) {
			return 0;
		}
		if (pkt_len == 0) {
			continue;
		}
		ogg_br_t br = {pkt, pkt + pkt_len, 0, 0, 0};
		if (br_bits(&br, 1) != 0) {
			continue;
		}
		int mode_idx = (int)br_bits(&br, f->mode_bits);
		if (br.eof || mode_idx >= f->mode_count) {
			return 0;
		}

		const ogg_mode_t    *mode = &f->modes[mode_idx];
		const ogg_mapping_t *map  = &f->mappings[mode->mapping];
		int                  bf = mode->blockflag, n = f->blocksize[bf], n2 = n >> 1;
		int                  prev = bf ? (int)br_bits(&br, 1) : 0, next = bf ? (int)br_bits(&br, 1) : 0;
		int                  left_start  = (bf && !prev) ? ((n - f->blocksize[0]) >> 2) : 0;
		int                  right_start = (bf && !next) ? ((n * 3 - f->blocksize[0]) >> 2) : n2;
		int                  right_end   = (bf && !next) ? ((n * 3 + f->blocksize[0]) >> 2) : n;

		uint8_t zero_ch[256], real_zero[256];
		for (int i = 0; i < f->channels; ++i) {
			zero_ch[i]             = 0;
			const ogg_floor1_t *g  = &f->floors[map->submap_floor[map->mux[i]]];
			int16_t            *fy = f->final_y + i * 256;
			if (!br_bits(&br, 1)) {
				zero_ch[i] = 1;
				continue;
			}
			int     range = range_list[g->multiplier - 1], rb = range_bits[g->multiplier - 1], of = 2;
			uint8_t s2[258];
			fy[0] = (int16_t)br_bits(&br, rb);
			fy[1] = (int16_t)br_bits(&br, rb);
			for (int j = 0; j < g->partitions; ++j) {
				int pc = g->part_class[j], cbits = g->class_sub[pc], csub = (1 << cbits) - 1;
				int cval = cbits ? br_huff(&br, &f->codebooks[g->class_master[pc]]) : 0;
				for (int k = 0; k < g->class_dim[pc]; ++k) {
					int bk = g->subclass_books[pc][cval & csub];
					cval >>= cbits;
					fy[of++] = (bk >= 0) ? (int16_t)br_huff(&br, &f->codebooks[bk]) : 0;
				}
			}
			if (br.eof) {
				zero_ch[i] = 1;
				continue;
			}
			s2[0] = s2[1] = 1;
			for (int j = 2; j < g->values; ++j) {
				int lo = g->low_nb[j], hi = g->high_nb[j], dy = fy[hi] - fy[lo];
				int off_y = ((dy < 0 ? -dy : dy) * (g->x_list[j] - g->x_list[lo])) / (g->x_list[hi] - g->x_list[lo]);
				int pred  = dy < 0 ? fy[lo] - off_y : fy[lo] + off_y;
				int val = fy[j], hi_r = range - pred, lo_r = pred, room = (hi_r < lo_r ? hi_r : lo_r) << 1;
				if (val) {
					s2[lo] = s2[hi] = s2[j] = 1;
					fy[j]                   = (int16_t)(val >= room ? (hi_r > lo_r ? val - lo_r + pred : pred - val + hi_r - 1)
					                                                : ((val & 1) ? pred - ((val + 1) >> 1) : pred + (val >> 1)));
				}
				else {
					s2[j] = 0;
					fy[j] = (int16_t)pred;
				}
			}
			for (int j = 0; j < g->values; ++j) {
				if (!s2[j]) {
					fy[j] = -1;
				}
			}
		}

		memcpy(real_zero, zero_ch, (size_t)f->channels);
		for (int i = 0; i < map->coupling_steps; ++i) {
			if (!zero_ch[map->mag[i]] || !zero_ch[map->ang[i]]) {
				zero_ch[map->mag[i]] = zero_ch[map->ang[i]] = 0;
			}
		}

		for (int i = 0; i < f->channels; ++i) {
			memset(f->chan_buf[i], 0, (size_t)n2 * sizeof(float));
		}
		for (int i = 0; i < map->submaps; ++i) {
			float  *rbufs[256];
			uint8_t dnd[256];
			int     ch = 0;
			for (int j = 0; j < f->channels; ++j) {
				if (map->mux[j] == i) {
					dnd[ch]   = zero_ch[j];
					rbufs[ch] = f->chan_buf[j];
					++ch;
				}
			}
			decode_residue(f, &br, rbufs, ch, n2, map->submap_residue[i], dnd);
		}

		for (int i = map->coupling_steps - 1; i >= 0; --i) {
			float *restrict m = f->chan_buf[map->mag[i]], *restrict a = f->chan_buf[map->ang[i]];
			for (int j = 0; j < n2; ++j) {
				float mv = m[j], av = a[j], sa = mv > 0.0f ? av : -av;
				m[j] = av > 0.0f ? mv : mv + sa;
				a[j] = av > 0.0f ? mv - sa : mv;
			}
		}

		for (int i = 0; i < f->channels; ++i) {
			if (real_zero[i]) {
				memset(f->chan_buf[i], 0, (size_t)n * sizeof(float));
			}
			else {
				apply_floor1(&f->floors[map->submap_floor[map->mux[i]]], f->final_y + i * 256, f->inv_db, f->chan_buf[i], n2);
				imdct_run(&f->imdct[bf], f->chan_buf[i], f->fft_re, f->fft_im);
			}
		}

		int prev_len = f->prev_len;
		if (prev_len > 0) {
			const float *restrict w = (prev_len == (f->blocksize[0] >> 1)) ? f->imdct[0].window : f->imdct[1].window;
			for (int i = 0; i < f->channels; ++i) {
				float *restrict cb       = f->chan_buf[i] + left_start;
				const float *restrict pw = f->prev_win[i];
				for (int j = 0; j < prev_len; ++j) {
					cb[j] = cb[j] * w[j] + pw[j] * w[prev_len - 1 - j];
				}
			}
		}

		int next_prev = right_end - right_start;
		f->prev_len   = next_prev;
		for (int i = 0; i < f->channels; ++i) {
			memcpy(f->prev_win[i], f->chan_buf[i] + right_start, (size_t)next_prev * sizeof(float));
		}
		if (prev_len == 0) {
			continue;
		}

		int count = right_start - left_start;
		if (last_on_page && (f->page_flags & 4) && f->page_granule >= 0 && f->sample_offset + count > f->page_granule) {
			int64_t rem = f->page_granule - f->sample_offset;
			count       = rem > 0 ? (int)rem : 0;
		}
		f->out_start = left_start;
		f->out_end   = left_start + count;
		f->sample_offset += count;
		if (count > 0) {
			return count;
		}
	}
}

// Public API

iron_ogg_t *iron_ogg_open_memory(const uint8_t *data, int len) {
	if (!data || len < 27) {
		return NULL;
	}
	iron_ogg_t *f = (iron_ogg_t *)calloc(1, sizeof(iron_ogg_t));
	if (!f) {
		return NULL;
	}
	f->data     = data;
	f->data_len = len;

	const uint8_t *pkt;
	int            pkt_len, lop;
	if (!ogg_next_packet(f, &pkt, &pkt_len, &lop) || pkt_len < 30 || pkt[0] != 1 || memcmp(pkt + 1, "vorbis", 6) != 0 || read_u32le(pkt + 7) != 0) {
		goto fail;
	}
	f->channels     = pkt[11];
	f->sample_rate  = (int)read_u32le(pkt + 12);
	f->blocksize[0] = 1 << (pkt[28] & 0x0f);
	f->blocksize[1] = 1 << (pkt[28] >> 4);
	if (f->channels <= 0 || f->sample_rate <= 0 || f->blocksize[0] < 64 || f->blocksize[1] < f->blocksize[0] || f->blocksize[1] > 8192 || !(pkt[29] & 1)) {
		goto fail;
	}
	if (!ogg_next_packet(f, &pkt, &pkt_len, &lop) || pkt_len < 7 || pkt[0] != 3 || memcmp(pkt + 1, "vorbis", 6) != 0) {
		goto fail;
	}
	if (!ogg_next_packet(f, &pkt, &pkt_len, &lop) || !parse_setup(f, pkt, pkt_len)) {
		goto fail;
	}

	double dbv = 1.0;
	for (int i = 255; i >= 0; --i) {
		f->inv_db[i] = (float)dbv;
		dbv *= 0.9389798010476961;
	}
	if (!imdct_init(&f->imdct[0], f->blocksize[0]) || !imdct_init(&f->imdct[1], f->blocksize[1])) {
		goto fail;
	}

	f->chan_buf = (float **)calloc((size_t)f->channels, sizeof(float *));
	f->prev_win = (float **)calloc((size_t)f->channels, sizeof(float *));
	f->final_y  = (int16_t *)malloc((size_t)f->channels * 256 * sizeof(int16_t));
	f->fft_re   = (float *)malloc((size_t)(f->blocksize[1] >> 2) * sizeof(float));
	f->fft_im   = (float *)malloc((size_t)(f->blocksize[1] >> 2) * sizeof(float));
	if (!f->chan_buf || !f->prev_win || !f->final_y || !f->fft_re || !f->fft_im) {
		goto fail;
	}
	for (int i = 0; i < f->channels; ++i) {
		f->chan_buf[i] = (float *)calloc((size_t)f->blocksize[1], sizeof(float));
		f->prev_win[i] = (float *)calloc((size_t)(f->blocksize[1] >> 1), sizeof(float));
		if (!f->chan_buf[i] || !f->prev_win[i]) {
			goto fail;
		}
	}

	f->first_audio_pos = f->pos;
	f->seg_idx         = f->seg_count;
	return f;
fail:
	iron_ogg_close(f);
	return NULL;
}

void iron_ogg_close(iron_ogg_t *f) {
	if (!f) {
		return;
	}
	for (int i = 0; f->codebooks && i < f->codebook_count; ++i) {
		free(f->codebooks[i].fast);
		free(f->codebooks[i].slow);
		free(f->codebooks[i].vq);
	}
	free(f->codebooks);
	free(f->floors);
	for (int i = 0; f->residues && i < f->residue_count; ++i) {
		free(f->residues[i].classdata);
	}
	free(f->residues);
	for (int i = 0; f->mappings && i < f->mapping_count; ++i) {
		free(f->mappings[i].mux);
		free(f->mappings[i].mag);
		free(f->mappings[i].ang);
	}
	free(f->mappings);
	for (int i = 0; i < 2; ++i) {
		free(f->imdct[i].tw_re);
		free(f->imdct[i].tw_im);
		free(f->imdct[i].fft_tw);
		free(f->imdct[i].bitrev);
		free(f->imdct[i].window);
	}
	for (int i = 0; f->chan_buf && i < f->channels; ++i) {
		free(f->chan_buf[i]);
	}
	for (int i = 0; f->prev_win && i < f->channels; ++i) {
		free(f->prev_win[i]);
	}
	free(f->chan_buf);
	free(f->prev_win);
	free(f->final_y);
	free(f->fft_re);
	free(f->fft_im);
	free(f->cls_buf);
	free(f->pkt_buf);
	free(f);
}

int iron_ogg_channels(iron_ogg_t *f) {
	return f ? f->channels : 0;
}

int iron_ogg_sample_rate(iron_ogg_t *f) {
	return f ? f->sample_rate : 0;
}

unsigned int iron_ogg_stream_length_in_samples(iron_ogg_t *f) {
	if (!f) {
		return 0;
	}
	if (!f->total_valid) {
		for (int p = f->data_len - 27; p >= f->first_audio_pos; --p) {
			if (f->data[p] == 'O' && f->data[p + 1] == 'g' && f->data[p + 2] == 'g' && f->data[p + 3] == 'S' && read_u32le(f->data + p + 14) == f->serial) {
				int64_t g = read_i64le(f->data + p + 6);
				if (g >= 0) {
					f->total_samples = (uint32_t)g;
					break;
				}
			}
		}
		f->total_valid = 1;
	}
	return f->total_samples;
}

float iron_ogg_stream_length_in_seconds(iron_ogg_t *f) {
	return (f && f->sample_rate > 0) ? (float)iron_ogg_stream_length_in_samples(f) / (float)f->sample_rate : 0.0f;
}

int iron_ogg_get_sample_offset(iron_ogg_t *f) {
	return f ? (int)(f->sample_offset - (f->out_end - f->out_start)) : 0;
}

void iron_ogg_seek_start(iron_ogg_t *f) {
	if (!f) {
		return;
	}
	f->pos       = f->first_audio_pos;
	f->seg_count = f->seg_idx = f->prev_len = f->out_start = f->out_end = 0;
	f->sample_offset                                                    = 0;
}

int iron_ogg_get_samples_float(iron_ogg_t *f, int channels, float **buffer, int num_samples) {
	if (!f || channels <= 0 || num_samples <= 0) {
		return 0;
	}
	int n = 0;
	while (n < num_samples) {
		if (f->out_start >= f->out_end && decode_frame(f) == 0) {
			break;
		}
		int avail = f->out_end - f->out_start;
		int take  = (num_samples - n) < avail ? (num_samples - n) : avail;
		int lim   = channels < f->channels ? channels : f->channels;
		for (int c = 0; c < lim; ++c) {
			memcpy(buffer[c] + n, f->chan_buf[c] + f->out_start, (size_t)take * sizeof(float));
		}
		for (int c = lim; c < channels; ++c) {
			memset(buffer[c] + n, 0, (size_t)take * sizeof(float));
		}
		f->out_start += take;
		n += take;
	}
	return n;
}

static inline short float_to_s16(float x) {
	float s = x * 32768.0f;
	s       = s > 32767.0f ? 32767.0f : (s < -32768.0f ? -32768.0f : s);
	return (short)(int)(s >= 0.0f ? s + 0.5f : s - 0.5f);
}

int iron_ogg_decode_memory(const uint8_t *mem, int len, int *channels, int *sample_rate, short **output) {
	*output       = NULL;
	iron_ogg_t *f = iron_ogg_open_memory(mem, len);
	if (!f) {
		return -1;
	}
	int ch       = f->channels;
	*channels    = ch;
	*sample_rate = f->sample_rate;

	uint32_t est = iron_ogg_stream_length_in_samples(f);
	size_t   cap = est > 0 ? (size_t)est + (size_t)f->blocksize[1] : 4096;
	short   *pcm = (short *)malloc(cap * (size_t)ch * sizeof(short));
	if (!pcm) {
		iron_ogg_close(f);
		return -1;
	}

	size_t total = 0;
	int    n;
	while ((n = decode_frame(f)) > 0) {
		if (total + (size_t)n > cap) {
			cap        = (total + (size_t)n) * 2;
			short *npc = (short *)realloc(pcm, cap * (size_t)ch * sizeof(short));
			if (!npc) {
				free(pcm);
				iron_ogg_close(f);
				return -1;
			}
			pcm = npc;
		}
		short *restrict dst = pcm + total * (size_t)ch;
		int st              = f->out_start;
		if (ch == 2) {
			const float *restrict l = f->chan_buf[0] + st, *restrict r = f->chan_buf[1] + st;
			for (int i = 0; i < n; ++i) {
				dst[i * 2 + 0] = float_to_s16(l[i]);
				dst[i * 2 + 1] = float_to_s16(r[i]);
			}
		}
		else if (ch == 1) {
			const float *restrict m = f->chan_buf[0] + st;
			for (int i = 0; i < n; ++i) {
				dst[i] = float_to_s16(m[i]);
			}
		}
		else {
			for (int i = 0; i < n; ++i) {
				for (int c = 0; c < ch; ++c) {
					dst[i * ch + c] = float_to_s16(f->chan_buf[c][st + i]);
				}
			}
		}
		total += (size_t)n;
	}

	iron_ogg_close(f);
	*output = pcm;
	return (int)total;
}

#endif
