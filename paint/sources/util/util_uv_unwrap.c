
#include "../global.h"
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Angle threshold for chart grouping, in degrees
#define UV_ANGLE_THRESHOLD 66.0f
#define UV_PACK_MARGIN     0.001f
#define UV_GRID_MAX        128
#define UV_ATLAS_W         768
#define UV_ATLAS_H_MAX     (UV_ATLAS_W * 2)
#define UV_ATLAS_WORDS     (UV_ATLAS_W / 64)
#define UV_CACHE_DIM       64
#define UV_MAX_PROBES      12
#define UV_TINY_CELLS      2.0f
#define UV_HULL_COLS       256
#define UV_BLK             4
#define UV_BLK_W           (UV_ATLAS_W / UV_BLK)
#ifndef UV_MAX_THREADS
#define UV_MAX_THREADS 16
#endif
#define UV_MAX_PAIRS 4

float util_uv_unwrap_margin   = UV_PACK_MARGIN;
int   util_uv_unwrap_rotation = 0; // Quarter turns of the packed uv map
float util_uv_unwrap_angle    = UV_ANGLE_THRESHOLD;

typedef struct {
	int16_t x, y, z;
	int     id;
} uv_pos_entry_t;

typedef struct {
	int eb, fe, next;
} uv_edge_node_t;

typedef struct {
	int key, stamp, face;
} uv_vray_slot_t;

typedef struct {
	float u, v;
} uv_pt_t;

typedef struct {
	float ux, uy, uz, vx, vy, vz;
} uv_basis_t;

typedef struct {
	float key;
	int   id;
} uv_sort_t;

typedef struct {
	uint64_t *bits;
	int       w, h, nw;
	int       pr[UV_MAX_PROBES], pc[UV_MAX_PROBES], nprobes;
	int       run_row, run_len, r4_row, r4_len;
	bool      solid;
} uv_mask_t;

typedef struct {
	float u, v;
	int   rot, mw, mh;
} uv_place_t;

typedef struct {
	float x0, y0, x1, y1;
	int   v0, v1, face;
} uv_seg_t;

typedef struct {
	int start, len, cid;
} uv_task_t;

typedef struct {
	void *ctx;
	int   tid, nthreads;
} uv_worker_t;

static void uv_parallel(int nthreads, void (*fn)(void *), void *ctx) {
	if (nthreads > UV_MAX_THREADS) {
		nthreads = UV_MAX_THREADS;
	}
	if (nthreads <= 1) {
		uv_worker_t w = {ctx, 0, 1};
		fn(&w);
		return;
	}
	iron_thread_t threads[UV_MAX_THREADS];
	uv_worker_t   workers[UV_MAX_THREADS];
	for (int i = 0; i < nthreads; i++) {
		workers[i] = (uv_worker_t){ctx, i, nthreads};
	}
	for (int i = 1; i < nthreads; i++) {
		iron_thread_init(&threads[i], fn, &workers[i]);
	}
	fn(&workers[0]);
	for (int i = 1; i < nthreads; i++) {
		iron_thread_wait_and_destroy(&threads[i]);
	}
}

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
static inline int uv_ctz64(uint64_t v) {
	unsigned long idx;
	_BitScanForward64(&idx, v);
	return (int)idx;
}
static inline int uv_clz64(uint64_t v) {
	unsigned long idx;
	_BitScanReverse64(&idx, v);
	return 63 - (int)idx;
}
static inline int uv_popcnt64(uint64_t v) {
	return (int)__popcnt64(v);
}
#else
static inline int uv_ctz64(uint64_t v) {
	return __builtin_ctzll(v);
}
static inline int uv_clz64(uint64_t v) {
	return __builtin_clzll(v);
}
static inline int uv_popcnt64(uint64_t v) {
	return __builtin_popcountll(v);
}
#endif

static uint32_t uv_next_pow2(uint32_t v) {
	if (v <= 1) {
		return 1;
	}
	v--;
	v |= v >> 1;
	v |= v >> 2;
	v |= v >> 4;
	v |= v >> 8;
	v |= v >> 16;
	return v + 1;
}

static inline uint32_t uv_hash_pos(int16_t x, int16_t y, int16_t z) {
	uint32_t h = (uint32_t)(x + 32768);
	h          = h * 2654435761u ^ (uint32_t)(y + 32768);
	return h * 2654435761u ^ (uint32_t)(z + 32768);
}

static int uv_pt_cmp(const void *a, const void *b) {
	const uv_pt_t *p = (const uv_pt_t *)a;
	const uv_pt_t *q = (const uv_pt_t *)b;
	if (p->u != q->u) {
		return p->u < q->u ? -1 : 1;
	}
	return p->v != q->v ? (p->v < q->v ? -1 : 1) : 0;
}

static int uv_sort_cmp(const void *a, const void *b) {
	float ka = ((const uv_sort_t *)a)->key;
	float kb = ((const uv_sort_t *)b)->key;
	return ka != kb ? (ka > kb ? -1 : 1) : 0;
}

static inline float uv_cross(uv_pt_t o, uv_pt_t a, uv_pt_t b) {
	return (a.u - o.u) * (b.v - o.v) - (a.v - o.v) * (b.u - o.u);
}

// Stack-only convex hull directly from interleaved float UV array
static int uv_convex_hull_f(const float *uv, int n, uv_pt_t *out) {
	uv_pt_t pts[UV_HULL_COLS * 2];
	int     pn = 0;
	if (n <= UV_HULL_COLS * 2) {
		for (int i = 0; i < n; i++) {
			pts[i] = (uv_pt_t){uv[i * 2], uv[i * 2 + 1]};
		}
		pn = n;
	}
	else {
		float min_u = FLT_MAX, max_u = -FLT_MAX;
		for (int i = 0; i < n; i++) {
			min_u = fminf(min_u, uv[i * 2]);
			max_u = fmaxf(max_u, uv[i * 2]);
		}
		if (max_u - min_u < 1e-12f) {
			return 0;
		}
		float   col_scale = (UV_HULL_COLS - 1) / (max_u - min_u);
		uv_pt_t col_min[UV_HULL_COLS], col_max[UV_HULL_COLS];
		bool    col_used[UV_HULL_COLS] = {0};
		for (int i = 0; i < n; i++) {
			float u = uv[i * 2], v = uv[i * 2 + 1];
			int   col = (int)((u - min_u) * col_scale);
			if (col < 0) {
				col = 0;
			}
			else if (col >= UV_HULL_COLS) {
				col = UV_HULL_COLS - 1;
			}
			if (!col_used[col]) {
				col_used[col] = true;
				col_min[col]  = (uv_pt_t){u, v};
				col_max[col]  = (uv_pt_t){u, v};
			}
			else {
				if (v < col_min[col].v || (v == col_min[col].v && u < col_min[col].u)) {
					col_min[col] = (uv_pt_t){u, v};
				}
				if (v > col_max[col].v || (v == col_max[col].v && u > col_max[col].u)) {
					col_max[col] = (uv_pt_t){u, v};
				}
			}
		}
		for (int col = 0; col < UV_HULL_COLS; col++) {
			if (col_used[col]) {
				pts[pn++] = col_min[col];
				pts[pn++] = col_max[col];
			}
		}
	}
	qsort(pts, pn, sizeof(uv_pt_t), uv_pt_cmp);
	int k = 0;
	for (int i = 0; i < pn; i++) {
		while (k >= 2 && uv_cross(out[k - 2], out[k - 1], pts[i]) <= 0.0f) {
			k--;
		}
		out[k++] = pts[i];
	}
	int lower = k + 1;
	for (int i = pn - 2; i >= 0; i--) {
		while (k >= lower && uv_cross(out[k - 2], out[k - 1], pts[i]) <= 0.0f) {
			k--;
		}
		out[k++] = pts[i];
	}
	return k - 1;
}

static void uv_min_rect_dir(const uv_pt_t *hull, int hn, bool by_max_dim, float *out_cx, float *out_cy) {
	float best_area = FLT_MAX;
	int   step      = hn > 360 ? hn / 360 : 1;
	for (int i = -1; i < hn; i += step) {
		float dx = 1.0f, dy = 0.0f;
		if (i >= 0) {
			uv_pt_t a = hull[i], b = hull[(i + 1) % hn];
			dx        = b.u - a.u;
			dy        = b.v - a.v;
			float len = sqrtf(dx * dx + dy * dy);
			if (len < 1e-12f) {
				continue;
			}
			dx /= len;
			dy /= len;
		}
		float min_d = FLT_MAX, max_d = -FLT_MAX, min_p = FLT_MAX, max_p = -FLT_MAX;
		for (int j = 0; j < hn; j++) {
			float d = hull[j].u * dx + hull[j].v * dy;
			float p = hull[j].v * dx - hull[j].u * dy;
			min_d   = fminf(min_d, d);
			max_d   = fmaxf(max_d, d);
			min_p   = fminf(min_p, p);
			max_p   = fmaxf(max_p, p);
		}
		float sd   = max_d - min_d;
		float sp   = max_p - min_p;
		float area = by_max_dim ? (sd > sp ? sd : sp) : sd * sp;
		if (area < best_area) {
			best_area = area;
			*out_cx   = dx;
			*out_cy   = dy;
		}
	}
}

// ---- Exact-shape bitmask + free-rect float packer ----

static inline uint64_t uv_atlas_slice(const uint64_t *row, int bit_pos) {
	int      pw = bit_pos >> 6, pb = bit_pos & 63;
	uint64_t v = row[pw] >> pb;
	if (pb && pw + 1 < UV_ATLAS_WORDS) {
		v |= row[pw + 1] << (64 - pb);
	}
	return v;
}

static int uv_row_max_run(const uint64_t *row, int nw, uint64_t xor_mask) {
	int best = 0, cur = 0;
	for (int w = 0; w < nw; w++) {
		uint64_t v = row[w] ^ xor_mask;
		if (v == ~0ULL) {
			cur += 64;
			if (cur > best) {
				best = cur;
			}
			continue;
		}
		if (!v) {
			cur = 0;
			continue;
		}
		int pos = 0;
		while (pos < 64) {
			uint64_t rem = v >> pos;
			if (!rem) {
				cur = 0;
				break;
			}
			int skip = uv_ctz64(rem);
			if (skip) {
				cur = 0;
			}
			pos += skip;
			uint64_t inv = (~v) >> pos;
			int      run = inv ? uv_ctz64(inv) : (64 - pos);
			cur += run;
			if (cur > best) {
				best = cur;
			}
			pos += run;
		}
	}
	return best;
}

static inline void uv_set_bit_span(uint64_t *row, int x0, int x1) {
	int w0 = x0 >> 6, w1 = x1 >> 6;
	if (w0 == w1) {
		row[w0] |= (~0ULL >> (63 - (x1 - x0))) << (x0 & 63);
	}
	else {
		row[w0] |= ~0ULL << (x0 & 63);
		for (int w = w0 + 1; w < w1; w++) {
			row[w] = ~0ULL;
		}
		row[w1] |= ~0ULL >> (63 - (x1 & 63));
	}
}

static void uv_rasterize_chart(const float *tri_uv, int fcount, float s, float r, uv_mask_t *m) {
	int mw = m->w, mh = m->h, nw = m->nw;
	memset(m->bits, 0, sizeof(uint64_t) * mh * nw);
	float r2 = 2.0f * r, inv_s = s > 1e-12f ? 1.0f / s : 0.0f;

	for (int fi = 0; fi < fcount; fi++) {
		const float *tp  = tri_uv + fi * 6;
		float        ru0 = tp[0], rv0 = tp[1], ru1 = tp[2], rv1 = tp[3], ru2 = tp[4], rv2 = tp[5];
		float        min_u = fminf(ru0, fminf(ru1, ru2)), max_u = fmaxf(ru0, fmaxf(ru1, ru2));
		float        min_v = fminf(rv0, fminf(rv1, rv2)), max_v = fmaxf(rv0, fmaxf(rv1, rv2));

		int bx0 = min_u > 0.0f ? (int)(min_u * s) : 0;
		int by0 = min_v > 0.0f ? (int)(min_v * s) : 0;
		int bx1 = (int)(max_u * s + r2);
		int by1 = (int)(max_v * s + r2);
		if (bx0 >= mw) {
			bx0 = mw - 1;
		}
		if (by0 >= mh) {
			by0 = mh - 1;
		}
		if (bx1 >= mw) {
			bx1 = mw - 1;
		}
		if (by1 >= mh) {
			by1 = mh - 1;
		}
		if (bx1 < bx0) {
			bx1 = bx0;
		}
		if (by1 < by0) {
			by1 = by0;
		}

		if (bx1 - bx0 <= 1 && by1 - by0 <= 1) {
			uint64_t *r0 = &m->bits[by0 * nw];
			r0[bx0 >> 6] |= 1ULL << (bx0 & 63);
			if (bx1 != bx0) {
				r0[bx1 >> 6] |= 1ULL << (bx1 & 63);
			}
			if (by1 != by0) {
				uint64_t *r1 = &m->bits[by1 * nw];
				r1[bx0 >> 6] |= 1ULL << (bx0 & 63);
				if (bx1 != bx0) {
					r1[bx1 >> 6] |= 1ULL << (bx1 & 63);
				}
			}
			continue;
		}
		if ((max_u - min_u <= inv_s && max_v - min_v <= inv_s) || bx0 == bx1 || by0 == by1) {
			for (int y = by0; y <= by1; y++) {
				uv_set_bit_span(&m->bits[y * nw], bx0, bx1);
			}
			continue;
		}

		float vx[3] = {ru0 * s + r, ru1 * s + r, ru2 * s + r};
		float vy[3] = {rv0 * s + r, rv1 * s + r, rv2 * s + r};
		float sign  = ((vx[1] - vx[0]) * (vy[2] - vy[0]) - (vx[2] - vx[0]) * (vy[1] - vy[0])) >= 0.0f ? 1.0f : -1.0f;
		float nx[3], ny[3], lim[3];
		int   ne = 0;
		for (int e = 0; e < 3; e++) {
			float ex = vx[(e + 1) % 3] - vx[e], ey = vy[(e + 1) % 3] - vy[e];
			float len = sqrtf(ex * ex + ey * ey);
			if (len < 1e-8f) {
				continue;
			}
			float inv = sign / len;
			nx[ne]    = ey * inv;
			ny[ne]    = -ex * inv;
			lim[ne]   = r + 0.5f * (fabsf(nx[ne]) + fabsf(ny[ne])) + nx[ne] * vx[e] + ny[ne] * vy[e];
			ne++;
		}
		if (ne < 3) {
			for (int y = by0; y <= by1; y++) {
				uv_set_bit_span(&m->bits[y * nw], bx0, bx1);
			}
			continue;
		}
		for (int y = by0; y <= by1; y++) {
			float fy = y + 0.5f, xl = (float)bx0, xr = (float)bx1;
			for (int e = 0; e < 3; e++) {
				float ce = ny[e] * fy - lim[e] + nx[e] * 0.5f;
				if (fabsf(nx[e]) < 1e-8f) {
					if (ce > 0.0f) {
						xl = 1.0f;
						xr = 0.0f;
						break;
					}
				}
				else if (nx[e] > 0.0f) {
					xr = fminf(xr, floorf(-ce / nx[e]));
				}
				else {
					xl = fmaxf(xl, ceilf(-ce / nx[e]));
				}
			}
			if (xl <= xr) {
				uv_set_bit_span(&m->bits[y * nw], (int)xl, (int)xr);
			}
		}
	}
}

static void uv_add_probe(uv_mask_t *m, int y, int col) {
	if (m->nprobes >= UV_MAX_PROBES) {
		return;
	}
	for (int j = 0; j < m->nprobes; j++) {
		if (m->pr[j] == y && m->pc[j] == col) {
			return;
		}
	}
	m->pr[m->nprobes] = y;
	m->pc[m->nprobes] = col;
	m->nprobes++;
}

static void uv_mask_finalize(uv_mask_t *m) {
	int      mw = m->w, mh = m->h, nw = m->nw;
	bool     solid   = (mw <= UV_CACHE_DIM && mh <= UV_CACHE_DIM);
	uint64_t full    = solid ? ((mw == 64) ? ~0ULL : ((1ULL << mw) - 1ULL)) : 0ULL;
	int      run_row = 0, run_len = 0, r4_row = 0, r4_len = 0;
	uint64_t tmp[UV_ATLAS_WORDS];

	for (int y = 0; y < mh; y++) {
		const uint64_t *row = &m->bits[y * nw];
		if (solid && row[0] != full) {
			solid = false;
		}
		int bits = 0;
		for (int w = 0; w < nw; w++) {
			bits += uv_popcnt64(row[w]);
		}
		if (bits > run_len) {
			int rl = uv_row_max_run(row, nw, 0ULL);
			if (rl > run_len) {
				run_len = rl;
				run_row = y;
			}
		}
		if (y + 3 < mh) {
			const uint64_t *r1 = &m->bits[(y + 1) * nw], *r2 = &m->bits[(y + 2) * nw], *r3 = &m->bits[(y + 3) * nw];
			int             b4 = 0;
			for (int w = 0; w < nw; w++) {
				tmp[w] = row[w] & r1[w] & r2[w] & r3[w];
				b4 += uv_popcnt64(tmp[w]);
			}
			if (b4 > r4_len) {
				int rl4 = uv_row_max_run(tmp, nw, 0ULL);
				if (rl4 > r4_len) {
					r4_len = rl4;
					r4_row = y;
				}
			}
		}
	}

	m->solid   = solid;
	m->run_row = run_row;
	m->run_len = run_len;
	m->r4_row  = r4_row;
	m->r4_len  = r4_len;
	m->nprobes = 0;

	int srows[6] = {run_row, r4_len > 0 ? r4_row + 1 : mh / 2, 0, mh - 1, mh / 2, mh / 4};
	for (int s = 0; s < 6 && m->nprobes < UV_MAX_PROBES; s++) {
		int y = srows[s];
		if (y < 0 || y >= mh) {
			continue;
		}
		const uint64_t *row  = &m->bits[y * nw];
		int             lcol = -1, rcol = -1;
		for (int w = 0; w < nw; w++) {
			if (row[w]) {
				lcol = (w << 6) + uv_ctz64(row[w]);
				break;
			}
		}
		if (lcol < 0) {
			continue;
		}
		for (int w = nw - 1; w >= 0; w--) {
			if (row[w]) {
				rcol = (w << 6) + (63 - uv_clz64(row[w]));
				break;
			}
		}
		if (s == 0 && rcol - lcol >= 4) {
			int mid = (lcol + rcol) >> 1;
			if (row[mid >> 6] & (1ULL << (mid & 63))) {
				uv_add_probe(m, y, mid);
			}
		}
		uv_add_probe(m, y, lcol);
		if (rcol != lcol) {
			uv_add_probe(m, y, rcol);
		}
	}
}

static void uv_mask_rotate(const uv_mask_t *src, int rot, uv_mask_t *dst) {
	int sw = src->w, sh = src->h, snw = src->nw;
	int dw = (rot & 1) ? sh : sw, dh = (rot & 1) ? sw : sh, dnw = (dw + 63) >> 6;
	dst->w  = dw;
	dst->h  = dh;
	dst->nw = dnw;
	memset(dst->bits, 0, sizeof(uint64_t) * dh * dnw);
	for (int y = 0; y < sh; y++) {
		const uint64_t *srow = &src->bits[y * snw];
		for (int w = 0; w < snw; w++) {
			uint64_t v = srow[w];
			while (v) {
				int x = (w << 6) + uv_ctz64(v);
				v &= v - 1;
				int dx = rot == 1 ? y : (rot == 2 ? sw - 1 - x : sh - 1 - y);
				int dy = rot == 1 ? sw - 1 - x : (rot == 2 ? sh - 1 - y : x);
				dst->bits[dy * dnw + (dx >> 6)] |= 1ULL << (dx & 63);
			}
		}
	}
	uv_mask_finalize(dst);
}

static inline bool uv_mask_fits(const uint64_t atlas[UV_ATLAS_H_MAX][UV_ATLAS_WORDS], const uv_mask_t *m, int x, int y) {
	int wx = x >> 6, bx = x & 63, nw = m->nw, mh = m->h;
	for (int r = 0; r < mh; r++) {
		const uint64_t *arow = atlas[y + r], *mrow = &m->bits[r * nw];
		for (int w = 0; w < nw; w++) {
			uint64_t mv = mrow[w];
			if (!mv) {
				continue;
			}
			if ((arow[wx + w] & (mv << bx)) || (bx && wx + w + 1 < UV_ATLAS_WORDS && (arow[wx + w + 1] & (mv >> (64 - bx))))) {
				return false;
			}
		}
	}
	return true;
}

static bool uv_mask_find_row(const uint64_t atlas[UV_ATLAS_H_MAX][UV_ATLAS_WORDS], const int *row_run, const int *row_run4, const uv_mask_t *m, int y,
                             int max_x, int *out_x) {
	if (row_run[y + m->run_row] < m->run_len || (m->r4_len && row_run4[y + m->r4_row] < m->r4_len)) {
		return false;
	}
	int np = m->nprobes;
	for (int x_chunk = 0; x_chunk <= max_x; x_chunk += 64) {
		int      rem  = max_x - x_chunk + 1;
		uint64_t cand = rem >= 64 ? ~0ULL : ((1ULL << rem) - 1ULL);
		for (int p = 0; p < np; p++) {
			cand &= ~uv_atlas_slice(atlas[y + m->pr[p]], x_chunk + m->pc[p]);
			if (!cand) {
				break;
			}
		}
		while (cand) {
			int x = x_chunk + uv_ctz64(cand);
			cand &= cand - 1;
			if (uv_mask_fits(atlas, m, x, y)) {
				*out_x = x;
				return true;
			}
		}
	}
	return false;
}

static bool uv_mask_find(const uint64_t atlas[UV_ATLAS_H_MAX][UV_ATLAS_WORDS], const int *row_run, const int *row_run4, const uv_mask_t *m, int start_y,
                         int max_y, int *out_x, int *out_y) {
	int max_x = UV_ATLAS_W - m->w;
	if (max_x < 0 || start_y > max_y) {
		return false;
	}
	int sy = m->h >= 8 ? (m->h >> 2) : 1;
	for (int y = start_y; y <= max_y; y += sy) {
		int fx;
		if (uv_mask_find_row(atlas, row_run, row_run4, m, y, max_x, &fx)) {
			if (sy > 1) {
				int lo = y - sy + 1;
				for (int ry = lo < start_y ? start_y : lo; ry < y; ry++) {
					int rfx;
					if (uv_mask_find_row(atlas, row_run, row_run4, m, ry, max_x, &rfx)) {
						*out_x = rfx;
						*out_y = ry;
						return true;
					}
				}
			}
			*out_x = fx;
			*out_y = y;
			return true;
		}
	}
	if (sy > 1) {
		int last_hit = start_y + ((max_y - start_y) / sy) * sy;
		for (int ry = last_hit + 1; ry <= max_y; ry++) {
			int rfx;
			if (uv_mask_find_row(atlas, row_run, row_run4, m, ry, max_x, &rfx)) {
				*out_x = rfx;
				*out_y = ry;
				return true;
			}
		}
	}
	return false;
}

static void uv_mask_stamp(uint64_t atlas[UV_ATLAS_H_MAX][UV_ATLAS_WORDS], int *row_run, int *row_run4, const uv_mask_t *m, int x, int y) {
	int wx = x >> 6, bx = x & 63, nw = m->nw, mh = m->h;
	for (int r = 0; r < mh; r++) {
		uint64_t       *arow    = atlas[y + r];
		const uint64_t *mrow    = &m->bits[r * nw];
		bool            changed = false;
		for (int w = 0; w < nw; w++) {
			uint64_t mv = mrow[w];
			if (!mv) {
				continue;
			}
			uint64_t lo = (mv << bx) & ~arow[wx + w];
			if (lo) {
				arow[wx + w] |= lo;
				changed = true;
			}
			if (bx && wx + w + 1 < UV_ATLAS_WORDS) {
				uint64_t hi = (mv >> (64 - bx)) & ~arow[wx + w + 1];
				if (hi) {
					arow[wx + w + 1] |= hi;
					changed = true;
				}
			}
		}
		if (changed) {
			row_run[y + r] = uv_row_max_run(arow, UV_ATLAS_WORDS, ~0ULL);
		}
	}
	uint64_t acc[UV_ATLAS_WORDS];
	int      y4_lo = y > 3 ? y - 3 : 0, y4_hi = y + mh - 1;
	if (y4_hi > UV_ATLAS_H_MAX - 4) {
		y4_hi = UV_ATLAS_H_MAX - 4;
	}
	for (int ry = y4_lo; ry <= y4_hi; ry++) {
		for (int w = 0; w < UV_ATLAS_WORDS; w++) {
			acc[w] = atlas[ry][w] | atlas[ry + 1][w] | atlas[ry + 2][w] | atlas[ry + 3][w];
		}
		row_run4[ry] = uv_row_max_run(acc, UV_ATLAS_WORDS, ~0ULL);
	}
}

static int uv_find_max_empty_rect(const uint64_t atlas[UV_ATLAS_H_MAX][UV_ATLAS_WORDS], int lim_h, int *rx0, int *ry0, int *rx1, int *ry1) {
	int bh_lim = lim_h / UV_BLK, h[UV_BLK_W + 1] = {0}, stk[UV_BLK_W + 1], best_area = 0;
	for (int by = 0; by < bh_lim; by++) {
		int      y0 = by * UV_BLK;
		uint64_t acc[UV_ATLAS_WORDS];
		for (int w = 0; w < UV_ATLAS_WORDS; w++) {
			acc[w] = atlas[y0][w] | atlas[y0 + 1][w] | atlas[y0 + 2][w] | atlas[y0 + 3][w];
		}
		for (int bx = 0; bx < UV_BLK_W; bx++) {
			h[bx] = (acc[bx >> 4] & (0xFULL << ((bx & 15) * 4))) ? 0 : (h[bx] + 1);
		}
		int sp = 0;
		for (int bx = 0; bx <= UV_BLK_W; bx++) {
			while (sp > 0 && h[stk[sp - 1]] > h[bx]) {
				int hh = h[stk[--sp]], xl = sp > 0 ? stk[sp - 1] + 1 : 0, a = (bx - xl) * hh;
				if (a > best_area) {
					best_area = a;
					*rx0      = xl * UV_BLK;
					*rx1      = bx * UV_BLK;
					*ry0      = (by - hh + 1) * UV_BLK;
					*ry1      = (by + 1) * UV_BLK;
				}
			}
			stk[sp++] = bx;
		}
	}
	return best_area * UV_BLK * UV_BLK;
}

static bool uv_pack_small_strip(uint64_t atlas[UV_ATLAS_H_MAX][UV_ATLAS_WORDS], int *cur_h_ptr, int *rem_list, int rem_count, const float *chart_w,
                                const float *chart_h, float s, float r, uv_place_t *place) {
	uv_sort_t *rs = (uv_sort_t *)malloc(sizeof(uv_sort_t) * rem_count);
	for (int i = 0; i < rem_count; i++) {
		int c = rem_list[i];
		rs[i] = (uv_sort_t){fminf(chart_w[c], chart_h[c]), c};
	}
	qsort(rs, rem_count, sizeof(uv_sort_t), uv_sort_cmp);
	for (int i = 0; i < rem_count; i++) {
		rem_list[i] = rs[i].id;
	}
	free(rs);

	int   cur_h = *cur_h_ptr, lim_h = cur_h > UV_ATLAS_W ? cur_h : UV_ATLAS_W, left = rem_count;
	float m2 = 2.0f * r;

	for (int pass = 0; pass < 8 && left > 0; pass++) {
		for (int rect_iter = 0; rect_iter < 64 && left > 0; rect_iter++) {
			int rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;
			if (uv_find_max_empty_rect(atlas, lim_h, &rx0, &ry0, &rx1, &ry1) <= 0) {
				break;
			}
			float rw = (float)(rx1 - rx0), rh = (float)(ry1 - ry0);
			float cur_x = 0.0f, cur_y = 0.0f, shelf = 0.0f;
			int   placed = 0, new_left = 0;

			for (int i = 0; i < left; i++) {
				int   c   = rem_list[i];
				float pw0 = chart_w[c] * s + m2, ph0 = chart_h[c] * s + m2, pw = pw0, ph = ph0;
				bool  rot = false, ok = false;

				if (shelf > 0.0f) {
					bool f0 = (cur_x + pw0 <= rw && ph0 <= shelf), f1 = (cur_x + ph0 <= rw && pw0 <= shelf);
					if (f0 || f1) {
						rot = f1 && (!f0 || ph0 < pw0);
						pw  = rot ? ph0 : pw0;
						ph  = rot ? pw0 : ph0;
						ok  = true;
					}
				}
				if (!ok) {
					float ny = cur_y + shelf, rem_h = rh - ny;
					bool  f0 = (pw0 <= rw && ph0 <= rem_h), f1 = (ph0 <= rw && pw0 <= rem_h);
					if (f0 || f1) {
						rot   = f1 && (!f0 || pw0 < ph0);
						pw    = rot ? ph0 : pw0;
						ph    = rot ? pw0 : ph0;
						cur_y = ny;
						cur_x = 0.0f;
						shelf = ph;
						ok    = true;
					}
				}
				if (ok) {
					place[c] = (uv_place_t){(float)rx0 + cur_x + r, (float)ry0 + cur_y + r, rot ? 4 : 5, 1, 1};
					cur_x += pw;
					placed++;
				}
				else {
					rem_list[new_left++] = c;
				}
			}

			int used_y1 = placed > 0 ? ry0 + (int)ceilf(cur_y + shelf) : ry1;
			if (used_y1 > ry1 || used_y1 <= ry0) {
				used_y1 = ry1;
			}
			if (placed > 0 && used_y1 > cur_h) {
				cur_h = used_y1;
			}
			for (int y = ry0; y < used_y1; y++) {
				uv_set_bit_span(atlas[y], rx0, rx1 - 1);
			}
			left = new_left;
		}
		if (left > 0) {
			double rem_area = 0.0;
			for (int i = 0; i < left; i++) {
				int c = rem_list[i];
				rem_area += (double)(chart_w[c] * s + m2) * (double)(chart_h[c] * s + m2);
			}
			int next_h = ((lim_h + (int)ceil(rem_area / UV_ATLAS_W * 1.1) + UV_BLK * 2) + UV_BLK - 1) & ~(UV_BLK - 1);
			if (next_h > UV_ATLAS_H_MAX) {
				next_h = UV_ATLAS_H_MAX;
			}
			if (next_h <= lim_h) {
				return false;
			}
			lim_h = next_h;
		}
	}
	*cur_h_ptr = cur_h;
	return left == 0;
}

typedef struct {
	const int       *big_ids, *c_fstart;
	const float     *tri_uv;
	uv_mask_t       *pre_masks;
	int              big_count;
	float            s, r;
	volatile int32_t next;
} uv_rast_ctx_t;

static void uv_rast_worker(void *param) {
	uv_rast_ctx_t *ctx = (uv_rast_ctx_t *)((uv_worker_t *)param)->ctx;
	while (true) {
		int bi = IRON_ATOMIC_INCREMENT(&ctx->next);
		if (bi >= ctx->big_count) {
			break;
		}
		int c = ctx->big_ids[bi], fs = ctx->c_fstart[c];
		uv_rasterize_chart(ctx->tri_uv + fs * 6, ctx->c_fstart[c + 1] - fs, ctx->s, ctx->r, &ctx->pre_masks[bi]);
		uv_mask_finalize(&ctx->pre_masks[bi]);
	}
}

static int uv_pack_strip(int chart_count, const int *order, const float *tri_uv, const int *c_fstart, const float *chart_w, const float *chart_h, float s,
                         float r, int nthreads, uint64_t atlas[UV_ATLAS_H_MAX][UV_ATLAS_WORDS], int *row_run, int *row_run4, uint64_t *rot_buf, int *rem_list,
                         uv_place_t *place) {
	int       *big_ids   = (int *)malloc(sizeof(int) * chart_count);
	uv_mask_t *pre_masks = (uv_mask_t *)malloc(sizeof(uv_mask_t) * chart_count);
	int        big_count = 0, rem_count = 0;
	size_t     total_words = 0;

	for (int i = 0; i < chart_count; i++) {
		int c = order[i];
		if (c_fstart[c + 1] == c_fstart[c]) {
			place[c] = (uv_place_t){0.0f, 0.0f, 5, 1, 1};
			continue;
		}
		if (fminf(chart_w[c], chart_h[c]) * s < UV_TINY_CELLS) {
			if (chart_w[c] * s + 2.0f * r > UV_ATLAS_W && chart_h[c] * s + 2.0f * r > UV_ATLAS_W) {
				free(big_ids);
				free(pre_masks);
				return 0;
			}
			rem_list[rem_count++] = c;
			continue;
		}
		int mw = (int)ceilf(chart_w[c] * s + 2.0f * r), mh = (int)ceilf(chart_h[c] * s + 2.0f * r);
		if (mw < 1) {
			mw = 1;
		}
		if (mh < 1) {
			mh = 1;
		}
		if (mw > UV_ATLAS_W || mh > UV_ATLAS_H_MAX) {
			free(big_ids);
			free(pre_masks);
			return 0;
		}
		int nw                  = (mw + 63) >> 6;
		big_ids[big_count]      = c;
		pre_masks[big_count].w  = mw;
		pre_masks[big_count].h  = mh;
		pre_masks[big_count].nw = nw;
		total_words += (size_t)mh * nw;
		big_count++;
	}

	uint64_t *all_bits = (uint64_t *)malloc(sizeof(uint64_t) * (total_words > 0 ? total_words : 1));
	size_t    off      = 0;
	for (int bi = 0; bi < big_count; bi++) {
		pre_masks[bi].bits = all_bits + off;
		off += (size_t)pre_masks[bi].h * pre_masks[bi].nw;
	}
	if (big_count > 0) {
		uv_rast_ctx_t rctx = {big_ids, c_fstart, tri_uv, pre_masks, big_count, s, r, 0};
		uv_parallel(big_count >= 4 ? nthreads : 1, uv_rast_worker, &rctx);
	}

	memset(atlas, 0, sizeof(uint64_t) * UV_ATLAS_H_MAX * UV_ATLAS_WORDS);
	for (int y = 0; y < UV_ATLAS_H_MAX; y++) {
		row_run[y]  = UV_ATLAS_W;
		row_run4[y] = UV_ATLAS_W;
	}
	int solid_cursor[UV_CACHE_DIM + 1][UV_CACHE_DIM + 1];
	memset(solid_cursor, 0, sizeof(solid_cursor));
	int min_y_run[UV_ATLAS_W + 1] = {0}, min_y_run4[UV_ATLAS_W + 1] = {0};

	uv_mask_t rmasks[4];
	size_t    stride = (size_t)UV_ATLAS_H_MAX * UV_ATLAS_WORDS;
	for (int k = 1; k < 4; k++) {
		rmasks[k].bits = rot_buf + (k - 1) * stride;
	}

	int cur_h = 0;
	for (int bi = 0; bi < big_count; bi++) {
		int c     = big_ids[bi];
		rmasks[0] = pre_masks[bi];
		int mw0 = rmasks[0].w, mh0 = rmasks[0].h;
		int nrot     = rmasks[0].solid ? (mw0 == mh0 ? 1 : 2) : ((mw0 <= 12 && mh0 <= 12) ? 2 : 4);
		int best_top = UV_ATLAS_H_MAX + 1, best_x = 0, best_y = 0, best_rot = -1;

		for (int rot = 0; rot < nrot; rot++) {
			int mh_r = (rot & 1) ? mw0 : mh0, mw_r = (rot & 1) ? mh0 : mw0;
			if (mw_r > UV_ATLAS_W) {
				continue;
			}
			int max_y = best_top - mh_r;
			if (max_y > UV_ATLAS_H_MAX - mh_r) {
				max_y = UV_ATLAS_H_MAX - mh_r;
			}
			int start_y = rmasks[0].solid ? solid_cursor[mw_r][mh_r] : 0;
			if (start_y > max_y) {
				continue;
			}
			if (rot > 0) {
				uv_mask_rotate(&rmasks[0], rot, &rmasks[rot]);
			}
			uv_mask_t *mk = &rmasks[rot];
			int        rl = mk->run_len;
			while (min_y_run[rl] < UV_ATLAS_H_MAX && row_run[min_y_run[rl]] < rl) {
				min_y_run[rl]++;
			}
			if (min_y_run[rl] - mk->run_row > start_y) {
				start_y = min_y_run[rl] - mk->run_row;
			}
			if (mk->r4_len) {
				int r4 = mk->r4_len;
				while (min_y_run4[r4] < UV_ATLAS_H_MAX - 3 && row_run4[min_y_run4[r4]] < r4) {
					min_y_run4[r4]++;
				}
				if (min_y_run4[r4] - mk->r4_row > start_y) {
					start_y = min_y_run4[r4] - mk->r4_row;
				}
			}
			if (start_y > max_y) {
				continue;
			}

			int fx, fy;
			if (uv_mask_find(atlas, row_run, row_run4, mk, start_y, max_y, &fx, &fy)) {
				int top = fy + mk->h;
				if (top < best_top || (top == best_top && (fy < best_y || (fy == best_y && fx < best_x)))) {
					best_top = top;
					best_x   = fx;
					best_y   = fy;
					best_rot = rot;
				}
				if (mk->solid && fy > solid_cursor[mk->w][mk->h]) {
					solid_cursor[mk->w][mk->h] = fy;
				}
				if (rot == 0 && mw0 <= 24 && mh0 <= 24 && best_top <= cur_h) {
					break;
				}
			}
			else if (mk->solid && max_y == UV_ATLAS_H_MAX - mk->h) {
				solid_cursor[mk->w][mk->h] = UV_ATLAS_H_MAX;
			}
		}

		if (best_rot < 0) {
			free(big_ids);
			free(pre_masks);
			free(all_bits);
			return 0;
		}
		uv_mask_stamp(atlas, row_run, row_run4, &rmasks[best_rot], best_x, best_y);
		if (best_y + rmasks[best_rot].h > cur_h) {
			cur_h = best_y + rmasks[best_rot].h;
		}
		place[c] = (uv_place_t){(float)best_x, (float)best_y, best_rot, mw0, mh0};
	}

	free(big_ids);
	free(pre_masks);
	free(all_bits);

	if (rem_count > 0 && !uv_pack_small_strip(atlas, &cur_h, rem_list, rem_count, chart_w, chart_h, s, r, place)) {
		return 0;
	}
	return cur_h > 0 ? cur_h : 1;
}

// ---- Projection & parallel race-free fold splitting ----

static uv_basis_t uv_basis_from_normal(float nx, float ny, float nz) {
	float rx = fabsf(ny) < 0.9f ? 0.0f : 1.0f, ry = 1.0f - rx;
	float ux = -nz * ry, uy = nz * rx, uz = nx * ry - ny * rx;
	float ul = sqrtf(ux * ux + uy * uy + uz * uz);
	if (ul > 1e-10f) {
		ux /= ul;
		uy /= ul;
		uz /= ul;
	}
	return (uv_basis_t){ux, uy, uz, ny * uz - nz * uy, nz * ux - nx * uz, nx * uy - ny * ux};
}

static void uv_avg_normal(const float *fnormals, const int *faces, int m, float *out_n) {
	float nx = 0.0f, ny = 0.0f, nz = 0.0f;
	for (int i = 0; i < m; i++) {
		nx += fnormals[faces[i] * 3];
		ny += fnormals[faces[i] * 3 + 1];
		nz += fnormals[faces[i] * 3 + 2];
	}
	float len = sqrtf(nx * nx + ny * ny + nz * nz);
	if (len > 1e-10f) {
		nx /= len;
		ny /= len;
		nz /= len;
	}
	out_n[0] = nx;
	out_n[1] = ny;
	out_n[2] = nz;
}

static inline float uv_orient2d(float ax, float ay, float bx, float by, float cx, float cy) {
	return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

static inline bool uv_seg_cross(const uv_seg_t *a, const uv_seg_t *b) {
	if (a->v0 == b->v0 || a->v0 == b->v1 || a->v1 == b->v0 || a->v1 == b->v1) {
		return false;
	}
	const float eps = 1e-12f;
	float       d1  = uv_orient2d(a->x0, a->y0, a->x1, a->y1, b->x0, b->y0);
	float       d2  = uv_orient2d(a->x0, a->y0, a->x1, a->y1, b->x1, b->y1);
	if ((d1 >= -eps && d2 >= -eps) || (d1 <= eps && d2 <= eps)) {
		return false;
	}
	float d3 = uv_orient2d(b->x0, b->y0, b->x1, b->y1, a->x0, a->y0);
	float d4 = uv_orient2d(b->x0, b->y0, b->x1, b->y1, a->x1, a->y1);
	return !((d3 >= -eps && d4 >= -eps) || (d3 <= eps && d4 <= eps));
}

static bool uv_add_pair(int *out_a, int *out_b, int *npairs, int max_pairs, int a, int b) {
	if (a == b) {
		return false;
	}
	for (int k = 0; k < *npairs; k++) {
		if (out_a[k] == a || out_b[k] == a || out_a[k] == b || out_b[k] == b) {
			return false;
		}
	}
	out_a[*npairs] = a;
	out_b[*npairs] = b;
	return ++(*npairs) >= max_pairs;
}

static int uv_chart_find_boverlap(const uint32_t *indices, const float *pa, const int *face_adj, const int *init_cid, const int *chart_id,
                                  const int *vert_canon, const int *faces, int m, int orig_c, int cid, const float n[3], uv_vray_slot_t **vht_ptr,
                                  uint32_t *vht_cap, int stamp_id, uv_seg_t **segs_ptr, int **cells_ptr, int *seg_cap, int *starts, int *fill, int **items_ptr,
                                  int *items_cap, int *out_a, int *out_b, int max_pairs) {
	uv_basis_t      b    = uv_basis_from_normal(n[0], n[1], n[2]);
	int             bseg = 0, vht_used = 0, npairs = 0, scap = *seg_cap;
	float           min_u = FLT_MAX, min_v = FLT_MAX, max_u = -FLT_MAX, max_v = -FLT_MAX;
	uv_seg_t       *segs  = *segs_ptr;
	int            *cells = *cells_ptr;
	uv_vray_slot_t *vht   = *vht_ptr;
	uint32_t        vcap = *vht_cap, vmask = vcap - 1;

	for (int i = 0; i < m; i++) {
		int f  = faces[i];
		int e0 = face_adj[f * 3], e1 = face_adj[f * 3 + 1], e2 = face_adj[f * 3 + 2];
		int bm = ((e0 == -1 || init_cid[e0] != orig_c || chart_id[e0] != cid) ? 1 : 0) | ((e1 == -1 || init_cid[e1] != orig_c || chart_id[e1] != cid) ? 2 : 0) |
		         ((e2 == -1 || init_cid[e2] != orig_c || chart_id[e2] != cid) ? 4 : 0);
		if (!bm) {
			continue;
		}
		float tu[3], tv[3];
		int   cv[3];
		for (int k = 0; k < 3; k++) {
			int   vi = indices[f * 3 + k];
			float px = pa[vi * 3], py = pa[vi * 3 + 1], pz = pa[vi * 3 + 2];
			tu[k] = px * b.ux + py * b.uy + pz * b.uz;
			tv[k] = px * b.vx + py * b.vy + pz * b.vz;
			cv[k] = vert_canon[vi];
		}

		if ((tu[1] - tu[0]) * (tv[2] - tv[0]) - (tu[2] - tu[0]) * (tv[1] - tv[0]) > 1e-12f) {
			for (int k = 0; k < 3; k++) {
				int k1 = (k + 1) % 3, k2 = (k + 2) % 3;
				if (!(tv[k1] <= tv[k] && tv[k2] > tv[k])) {
					continue;
				}
				if ((uint32_t)(vht_used * 2 + 4) >= vcap) {
					uint32_t        ncap = vcap * 2, nmsk = ncap - 1;
					uv_vray_slot_t *nht = (uv_vray_slot_t *)calloc(ncap, sizeof(uv_vray_slot_t));
					for (uint32_t s = 0; s < vcap; s++) {
						if (vht[s].stamp == stamp_id) {
							uint32_t h = ((uint32_t)vht[s].key * 2654435761u) & nmsk;
							while (nht[h].stamp == stamp_id) {
								h = (h + 1) & nmsk;
							}
							nht[h] = vht[s];
						}
					}
					free(vht);
					*vht_ptr = vht = nht;
					*vht_cap = vcap = ncap;
					vmask           = nmsk;
				}
				int      v     = cv[k];
				uint32_t h     = ((uint32_t)v * 2654435761u) & vmask;
				bool     found = false;
				while (vht[h].stamp == stamp_id) {
					if (vht[h].key == v) {
						if (vht[h].face != i && uv_add_pair(out_a, out_b, &npairs, max_pairs, vht[h].face, i)) {
							return npairs;
						}
						found = true;
						break;
					}
					h = (h + 1) & vmask;
				}
				if (!found) {
					vht[h] = (uv_vray_slot_t){v, stamp_id, i};
					vht_used++;
				}
			}
		}

		for (int e = 0; e < 3; e++) {
			if (!(bm & (1 << e))) {
				continue;
			}
			if (bseg >= scap) {
				*seg_cap = scap = scap * 2 + 64;
				*segs_ptr = segs = (uv_seg_t *)realloc(segs, sizeof(uv_seg_t) * scap);
				*cells_ptr = cells = (int *)realloc(cells, sizeof(int) * scap * 4);
			}
			int   k0 = e, k1 = (e + 1) % 3;
			float x0 = tu[k0], y0 = tv[k0], x1 = tu[k1], y1 = tv[k1];
			segs[bseg++] = (uv_seg_t){x0, y0, x1, y1, cv[k0], cv[k1], i};
			min_u        = fminf(min_u, fminf(x0, x1));
			max_u        = fmaxf(max_u, fmaxf(x0, x1));
			min_v        = fminf(min_v, fminf(y0, y1));
			max_v        = fmaxf(max_v, fmaxf(y0, y1));
		}
	}
	if (bseg < 2) {
		return npairs;
	}

	int gn   = (int)sqrtf((float)bseg);
	gn       = gn < 1 ? 1 : (gn > UV_GRID_MAX ? UV_GRID_MAX : gn);
	float su = max_u - min_u > 1e-12f ? gn / (max_u - min_u) : 0.0f;
	float sv = max_v - min_v > 1e-12f ? gn / (max_v - min_v) : 0.0f;
	int   cc = gn * gn;
	memset(starts, 0, sizeof(int) * (cc + 1));

	for (int i = 0; i < bseg; i++) {
		int x0 = (int)((fminf(segs[i].x0, segs[i].x1) - min_u) * su), y0 = (int)((fminf(segs[i].y0, segs[i].y1) - min_v) * sv);
		int x1 = (int)((fmaxf(segs[i].x0, segs[i].x1) - min_u) * su), y1 = (int)((fmaxf(segs[i].y0, segs[i].y1) - min_v) * sv);
		x0               = x0 < 0 ? 0 : (x0 >= gn ? gn - 1 : x0);
		y0               = y0 < 0 ? 0 : (y0 >= gn ? gn - 1 : y0);
		x1               = x1 < 0 ? 0 : (x1 >= gn ? gn - 1 : x1);
		y1               = y1 < 0 ? 0 : (y1 >= gn ? gn - 1 : y1);
		cells[i * 4]     = x0;
		cells[i * 4 + 1] = y0;
		cells[i * 4 + 2] = x1;
		cells[i * 4 + 3] = y1;
		for (int y = y0; y <= y1; y++) {
			for (int x = x0; x <= x1; x++) {
				starts[y * gn + x + 1]++;
			}
		}
	}
	for (int i = 0; i < cc; i++) {
		starts[i + 1] += starts[i];
	}
	if (starts[cc] > *items_cap) {
		*items_cap = starts[cc] * 2 + 64;
		*items_ptr = (int *)realloc(*items_ptr, sizeof(int) * (*items_cap));
	}
	int *items = *items_ptr;
	memcpy(fill, starts, sizeof(int) * cc);
	for (int i = 0; i < bseg; i++) {
		for (int y = cells[i * 4 + 1]; y <= cells[i * 4 + 3]; y++) {
			for (int x = cells[i * 4]; x <= cells[i * 4 + 2]; x++) {
				items[fill[y * gn + x]++] = i;
			}
		}
	}

	for (int cy = 0; cy < gn; cy++) {
		for (int cx = 0; cx < gn; cx++) {
			int c = cy * gn + cx;
			for (int p = starts[c]; p < starts[c + 1]; p++) {
				int      i = items[p], ix0 = cells[i * 4], iy0 = cells[i * 4 + 1];
				uv_seg_t sa  = segs[i];
				float    ax0 = fminf(sa.x0, sa.x1), ax1 = fmaxf(sa.x0, sa.x1), ay0 = fminf(sa.y0, sa.y1), ay1 = fmaxf(sa.y0, sa.y1);
				for (int q = p + 1; q < starts[c + 1]; q++) {
					int j = items[q];
					if (sa.face == segs[j].face) {
						continue;
					}
					int jx0 = cells[j * 4], jy0 = cells[j * 4 + 1];
					if ((ix0 > jx0 ? ix0 : jx0) != cx || (iy0 > jy0 ? iy0 : jy0) != cy) {
						continue;
					}
					uv_seg_t sb = segs[j];
					if (ax1 < fminf(sb.x0, sb.x1) || fmaxf(sb.x0, sb.x1) < ax0 || ay1 < fminf(sb.y0, sb.y1) || fmaxf(sb.y0, sb.y1) < ay0) {
						continue;
					}
					if (uv_seg_cross(&sa, &sb) && uv_add_pair(out_a, out_b, &npairs, max_pairs, sa.face, sb.face)) {
						return npairs;
					}
				}
			}
		}
	}
	return npairs;
}

typedef struct {
	const uint32_t  *indices;
	const float     *pa, *fnormals;
	const int       *face_adj, *vert_canon, *init_cid;
	int             *chart_id, *side, *c_faces;
	const uv_task_t *tasks;
	int              task_count, wave_limit;
	uv_task_t       *out_tasks;
	volatile int32_t next_task, out_count, next_cid;
} uv_split_ctx_t;

static void uv_split_worker(void *param) {
	uv_split_ctx_t *ctx     = (uv_split_ctx_t *)((uv_worker_t *)param)->ctx;
	uint32_t        vht_cap = 2048;
	uv_vray_slot_t *vht     = (uv_vray_slot_t *)calloc(vht_cap, sizeof(uv_vray_slot_t));
	int             seg_cap = 2048, items_cap = 2048, q_cap = 2048, p_cap = 256, stamp_id = 0, bis_stamp = 1;
	uv_seg_t       *segs    = (uv_seg_t *)malloc(sizeof(uv_seg_t) * seg_cap);
	int            *cells   = (int *)malloc(sizeof(int) * seg_cap * 4);
	int            *starts  = (int *)malloc(sizeof(int) * (UV_GRID_MAX * UV_GRID_MAX + 1));
	int            *fill    = (int *)malloc(sizeof(int) * (UV_GRID_MAX * UV_GRID_MAX));
	int            *items   = (int *)malloc(sizeof(int) * items_cap);
	int            *queue   = (int *)malloc(sizeof(int) * q_cap);
	uv_task_t      *pending = (uv_task_t *)malloc(sizeof(uv_task_t) * p_cap);

	while (true) {
		int ti = IRON_ATOMIC_INCREMENT(&ctx->next_task);
		if (ti >= ctx->task_count) {
			break;
		}
		uv_task_t t0 = ctx->tasks[ti];
		if (t0.len < 2) {
			continue;
		}
		if (t0.len > q_cap) {
			queue = (int *)realloc(queue, sizeof(int) * (q_cap = t0.len));
		}
		int orig_c = t0.cid, sp = 0;
		pending[sp++] = t0;

		while (sp > 0) {
			uv_task_t tk = pending[--sp];
			int       m = tk.len, cid = tk.cid;
			if (m < 2) {
				continue;
			}
			int  *fl = &ctx->c_faces[tk.start];
			float n[3];
			uv_avg_normal(ctx->fnormals, fl, m, n);

			int   worst_i = -1, best_i = -1;
			float min_dot = 0.0f, max_dot = -2.0f;
			for (int i = 0; i < m; i++) {
				int   f  = fl[i];
				float fx = ctx->fnormals[f * 3], fy = ctx->fnormals[f * 3 + 1], fz = ctx->fnormals[f * 3 + 2];
				if (fx * fx + fy * fy + fz * fz < 0.25f) {
					continue;
				}
				float d = fx * n[0] + fy * n[1] + fz * n[2];
				if (d < min_dot) {
					min_dot = d;
					worst_i = i;
				}
				if (d > max_dot) {
					max_dot = d;
					best_i  = i;
				}
			}

			int pa_arr[UV_MAX_PAIRS], pb_arr[UV_MAX_PAIRS], npairs = 0;
			if (best_i >= 0 && worst_i >= 0 && best_i != worst_i) {
				pa_arr[0] = best_i;
				pb_arr[0] = worst_i;
				npairs    = 1;
			}
			else {
				npairs = uv_chart_find_boverlap(ctx->indices, ctx->pa, ctx->face_adj, ctx->init_cid, ctx->chart_id, ctx->vert_canon, fl, m, orig_c, cid, n,
				                                &vht, &vht_cap, ++stamp_id, &segs, &cells, &seg_cap, starts, fill, &items, &items_cap, pa_arr, pb_arr,
				                                m >= 100000 ? UV_MAX_PAIRS : 1);
				if (npairs == 0) {
					continue;
				}
			}

			int nseeds = npairs * 2, s0 = bis_stamp, head = 0, tail = 0;
			bis_stamp += nseeds;
			for (int k = 0; k < npairs; k++) {
				ctx->side[fl[pa_arr[k]]] = s0 + k * 2;
				queue[tail++]            = fl[pa_arr[k]];
				ctx->side[fl[pb_arr[k]]] = s0 + k * 2 + 1;
				queue[tail++]            = fl[pb_arr[k]];
			}
			while (head < tail) {
				int cf = queue[head++], cs = ctx->side[cf];
				for (int s = 0; s < 3; s++) {
					int nf = ctx->face_adj[cf * 3 + s];
					if (nf == -1 || ctx->init_cid[nf] != orig_c || ctx->chart_id[nf] != cid || ctx->side[nf] >= s0) {
						continue;
					}
					ctx->side[nf] = cs;
					queue[tail++] = nf;
				}
			}

			int cnt[UV_MAX_PAIRS * 2 + 1] = {0}, off[UV_MAX_PAIRS * 2 + 2], cur_off[UV_MAX_PAIRS * 2 + 1];
			for (int i = 0; i < m; i++) {
				int sv = ctx->side[fl[i]];
				cnt[(sv >= s0 && sv < s0 + nseeds) ? (sv - s0) : nseeds]++;
			}
			int nonempty = 0;
			off[0]       = 0;
			for (int b = 0; b <= nseeds; b++) {
				nonempty += cnt[b] > 0;
				off[b + 1] = off[b] + cnt[b];
			}
			if (nonempty < 2) {
				continue;
			}

			memcpy(queue, fl, sizeof(int) * m);
			memcpy(cur_off, off, sizeof(int) * (nseeds + 1));
			for (int i = 0; i < m; i++) {
				int f = queue[i], sv = ctx->side[f];
				fl[cur_off[(sv >= s0 && sv < s0 + nseeds) ? (sv - s0) : nseeds]++] = f;
			}

			bool emit = (ctx->wave_limit > 0 && m >= ctx->wave_limit), kept = false;
			for (int b = 0; b <= nseeds; b++) {
				int blen = cnt[b];
				if (blen == 0) {
					continue;
				}
				int bst = off[b], bcid;
				if (!kept) {
					bcid = cid;
					kept = true;
				}
				else {
					bcid = IRON_ATOMIC_INCREMENT(&ctx->next_cid);
					for (int i = 0; i < blen; i++) {
						ctx->chart_id[fl[bst + i]] = bcid;
					}
				}
				if (blen >= 2) {
					if (emit) {
						ctx->out_tasks[IRON_ATOMIC_INCREMENT(&ctx->out_count)] = (uv_task_t){tk.start + bst, blen, bcid};
					}
					else {
						if (sp + 1 > p_cap) {
							pending = (uv_task_t *)realloc(pending, sizeof(uv_task_t) * (p_cap = p_cap * 2 + 4));
						}
						pending[sp++] = (uv_task_t){tk.start + bst, blen, bcid};
					}
				}
			}
		}
	}

	free(vht);
	free(segs);
	free(cells);
	free(starts);
	free(fill);
	free(items);
	free(queue);
	free(pending);
}

static int uv_split_folded(const uint32_t *indices, const float *pa, const float *fnormals, const int *face_adj, const int *vert_canon, int face_count,
                           int *chart_id, int chart_count, int nthreads) {
	int  cc      = chart_count > 0 ? chart_count : 1;
	int *c_start = (int *)calloc(cc + 1, sizeof(int)), *c_len = (int *)calloc(cc, sizeof(int));
	for (int f = 0; f < face_count; f++) {
		if (chart_id[f] >= 0) {
			c_len[chart_id[f]]++;
		}
	}
	int total_f = 0;
	for (int c = 0; c < chart_count; c++) {
		c_start[c] = total_f;
		total_f += c_len[c];
	}
	int *c_faces = (int *)malloc(sizeof(int) * (total_f > 0 ? total_f : 1));
	int *c_fill  = (int *)malloc(sizeof(int) * cc);
	memcpy(c_fill, c_start, sizeof(int) * cc);
	for (int f = 0; f < face_count; f++) {
		if (chart_id[f] >= 0) {
			c_faces[c_fill[chart_id[f]]++] = f;
		}
	}
	free(c_fill);

	uv_sort_t *cs = (uv_sort_t *)malloc(sizeof(uv_sort_t) * cc);
	for (int c = 0; c < chart_count; c++) {
		cs[c] = (uv_sort_t){(float)c_len[c], c};
	}
	qsort(cs, chart_count, sizeof(uv_sort_t), uv_sort_cmp);
	int        tcount = 0;
	uv_task_t *tasks  = (uv_task_t *)malloc(sizeof(uv_task_t) * cc);
	for (int i = 0; i < chart_count; i++) {
		int c = cs[i].id;
		if (c_len[c] >= 2) {
			tasks[tcount++] = (uv_task_t){c_start[c], c_len[c], c};
		}
	}
	free(cs);
	free(c_start);
	free(c_len);

	int *init_cid = (int *)malloc(sizeof(int) * (face_count > 0 ? face_count : 1));
	if (face_count > 0) {
		memcpy(init_cid, chart_id, sizeof(int) * face_count);
	}
	int *side = (int *)calloc(face_count > 0 ? face_count : 1, sizeof(int));

	int next_cid = chart_count, wave_limit = nthreads > 1 ? 65536 : 0;
	for (int wave = 0; tcount > 0; wave++) {
		if (wave >= 2) {
			wave_limit = 0;
		}
		uv_task_t     *out_tasks = (uv_task_t *)malloc(sizeof(uv_task_t) * (tcount * (UV_MAX_PAIRS * 2 + 1) + 1));
		uv_split_ctx_t ctx       = {indices, pa,    fnormals, face_adj,   vert_canon, init_cid, chart_id, side,
		                            c_faces, tasks, tcount,   wave_limit, out_tasks,  0,        0,        next_cid};
		uv_parallel(tcount >= 2 ? nthreads : 1, uv_split_worker, &ctx);
		next_cid = ctx.next_cid;
		free(tasks);
		tasks  = out_tasks;
		tcount = ctx.out_count;
		for (int i = 0; i < tcount; i++) {
			int *fl = &c_faces[tasks[i].start];
			for (int j = 0; j < tasks[i].len; j++) {
				init_cid[fl[j]] = tasks[i].cid;
				side[fl[j]]     = 0;
			}
		}
	}

	free(tasks);
	free(init_cid);
	free(side);
	free(c_faces);
	return next_cid;
}

// ---- Parallel geometry, hull/projection & output workers ----

typedef struct {
	const int16_t  *pos_in;
	const uint32_t *indices;
	float          *pa, *fnormals, *fareas;
	int             vertex_count, face_count;
} uv_norm_ctx_t;

static void uv_norm_v_worker(void *param) {
	uv_worker_t   *w   = (uv_worker_t *)param;
	uv_norm_ctx_t *ctx = (uv_norm_ctx_t *)w->ctx;
	int            i0  = (int)((int64_t)ctx->vertex_count * w->tid / w->nthreads);
	int            i1  = (int)((int64_t)ctx->vertex_count * (w->tid + 1) / w->nthreads);
	float          inv = 1.0f / 32767.0f;
	for (int i = i0; i < i1; i++) {
		ctx->pa[i * 3]     = ctx->pos_in[i * 4] * inv;
		ctx->pa[i * 3 + 1] = ctx->pos_in[i * 4 + 1] * inv;
		ctx->pa[i * 3 + 2] = ctx->pos_in[i * 4 + 2] * inv;
	}
}

static void uv_norm_f_worker(void *param) {
	uv_worker_t   *w   = (uv_worker_t *)param;
	uv_norm_ctx_t *ctx = (uv_norm_ctx_t *)w->ctx;
	int            f0  = (int)((int64_t)ctx->face_count * w->tid / w->nthreads);
	int            f1  = (int)((int64_t)ctx->face_count * (w->tid + 1) / w->nthreads);
	const float   *pa  = ctx->pa;
	for (int f = f0; f < f1; f++) {
		int   i0 = ctx->indices[f * 3], i1 = ctx->indices[f * 3 + 1], i2 = ctx->indices[f * 3 + 2];
		float e1x = pa[i1 * 3] - pa[i0 * 3], e1y = pa[i1 * 3 + 1] - pa[i0 * 3 + 1], e1z = pa[i1 * 3 + 2] - pa[i0 * 3 + 2];
		float e2x = pa[i2 * 3] - pa[i0 * 3], e2y = pa[i2 * 3 + 1] - pa[i0 * 3 + 1], e2z = pa[i2 * 3 + 2] - pa[i0 * 3 + 2];
		float nx = e1y * e2z - e1z * e2y, ny = e1z * e2x - e1x * e2z, nz = e1x * e2y - e1y * e2x;
		float len = sqrtf(nx * nx + ny * ny + nz * nz);
		if (len > 1e-10f) {
			nx /= len;
			ny /= len;
			nz /= len;
			ctx->fareas[f] = 0.5f * len;
		}
		else {
			nx = ny = nz   = 0.0f;
			ctx->fareas[f] = 0.0f;
		}
		ctx->fnormals[f * 3]     = nx;
		ctx->fnormals[f * 3 + 1] = ny;
		ctx->fnormals[f * 3 + 2] = nz;
	}
}

typedef struct {
	const uint32_t  *indices;
	const float     *pa, *fareas, *chart_n;
	const int       *c_fstart, *c_faces;
	float           *tri_uv, *chart_w, *chart_h, *chart_uv_area;
	int              chart_count;
	volatile int32_t next;
} uv_hull_ctx_t;

static void uv_hull_worker(void *param) {
	uv_hull_ctx_t *ctx = (uv_hull_ctx_t *)((uv_worker_t *)param)->ctx;
	uv_pt_t        hull[UV_HULL_COLS * 4 + 2];
	while (true) {
		int c = IRON_ATOMIC_INCREMENT(&ctx->next);
		if (c >= ctx->chart_count) {
			break;
		}
		float nx = ctx->chart_n[c * 3], ny = ctx->chart_n[c * 3 + 1], nz = ctx->chart_n[c * 3 + 2];
		float len = sqrtf(nx * nx + ny * ny + nz * nz);
		if (len > 1e-10f) {
			nx /= len;
			ny /= len;
			nz /= len;
		}
		uv_basis_t b  = uv_basis_from_normal(nx, ny, nz);
		int        fs = ctx->c_fstart[c], fn = ctx->c_fstart[c + 1] - fs;
		float      area3d = 0.0f, areauv = 0.0f, *ctri = ctx->tri_uv + fs * 6;

		for (int i = 0; i < fn; i++) {
			int    f  = ctx->c_faces[fs + i];
			float *tp = ctri + i * 6;
			area3d += ctx->fareas[f];
			for (int k = 0; k < 3; k++) {
				int   vi = ctx->indices[f * 3 + k];
				float px = ctx->pa[vi * 3], py = ctx->pa[vi * 3 + 1], pz = ctx->pa[vi * 3 + 2];
				tp[k * 2]     = px * b.ux + py * b.uy + pz * b.uz;
				tp[k * 2 + 1] = px * b.vx + py * b.vy + pz * b.vz;
			}
			areauv += 0.5f * fabsf((tp[2] - tp[0]) * (tp[5] - tp[1]) - (tp[4] - tp[0]) * (tp[3] - tp[1]));
		}

		float eq_s            = areauv > 1e-12f ? sqrtf(area3d / areauv) : 1.0f;
		eq_s                  = eq_s < 0.5f ? 0.5f : (eq_s > 4.0f ? 4.0f : eq_s);
		ctx->chart_uv_area[c] = areauv * eq_s * eq_s;

		float cx = 1.0f, cy = 0.0f;
		if (fn >= 1) {
			int hn = uv_convex_hull_f(ctri, fn * 3, hull);
			if (hn >= 3) {
				uv_min_rect_dir(hull, hn, ctx->chart_count == 1, &cx, &cy);
			}
		}

		float scx = cx * eq_s, scy = cy * eq_s;
		float min_u = FLT_MAX, min_v = FLT_MAX, max_u = -FLT_MAX, max_v = -FLT_MAX;
		for (int i = 0; i < fn * 3; i++) {
			float u = ctri[i * 2], v = ctri[i * 2 + 1];
			float ru = u * scx + v * scy, rv = v * scx - u * scy;
			ctri[i * 2]     = ru;
			ctri[i * 2 + 1] = rv;
			min_u           = fminf(min_u, ru);
			min_v           = fminf(min_v, rv);
			max_u           = fmaxf(max_u, ru);
			max_v           = fmaxf(max_v, rv);
		}
		for (int i = 0; i < fn * 3; i++) {
			ctri[i * 2] -= min_u;
			ctri[i * 2 + 1] -= min_v;
		}
		ctx->chart_w[c] = fmaxf(max_u - min_u, 1e-6f);
		ctx->chart_h[c] = fmaxf(max_v - min_v, 1e-6f);
	}
}

typedef struct {
	const int16_t    *pos_in, *nor_in;
	const uint32_t   *indices;
	int16_t          *pa_out, *na_out, *ta_out;
	uint32_t         *ia_out;
	const float      *tri_uv, *chart_w;
	const int        *c_fstart, *c_faces;
	const uv_place_t *place;
	int               out_v_count, chart_count, grot;
	float             best_s, best_r, inv_norm;
	volatile int32_t  next_c;
} uv_out_ctx_t;

static void uv_out_worker(void *param) {
	uv_worker_t  *w   = (uv_worker_t *)param;
	uv_out_ctx_t *ctx = (uv_out_ctx_t *)w->ctx;
	int           i0  = (int)((int64_t)ctx->out_v_count * w->tid / w->nthreads);
	int           i1  = (int)((int64_t)ctx->out_v_count * (w->tid + 1) / w->nthreads);
	for (int i = i0; i < i1; i++) {
		int vi = ctx->indices[i];
		memcpy(&ctx->pa_out[i * 4], &ctx->pos_in[vi * 4], sizeof(int16_t) * 4);
		ctx->na_out[i * 2]     = ctx->nor_in[vi * 2];
		ctx->na_out[i * 2 + 1] = ctx->nor_in[vi * 2 + 1];
		ctx->ia_out[i]         = i;
	}
	float ks = ctx->best_s * ctx->inv_norm, inv = ctx->inv_norm;
	while (true) {
		int c = IRON_ATOMIC_INCREMENT(&ctx->next_c);
		if (c >= ctx->chart_count) {
			break;
		}
		uv_place_t pl = ctx->place[c];
		float      au = 0.0f, av = 0.0f, cu = 0.0f, cv = 0.0f, bu = pl.u * inv, bv = pl.v * inv;
		float      ro = (pl.rot < 4 ? ctx->best_r : 0.0f) * inv;
		if (pl.rot == 0 || pl.rot == 5) {
			au = cv = ks;
			bu += ro;
			bv += ro;
		}
		else if (pl.rot == 1 || pl.rot == 4) {
			av = ks;
			cu = -ks;
			bu += ro;
			bv += (pl.rot == 1 ? (float)pl.mw - ctx->best_r : ctx->chart_w[c] * ctx->best_s) * inv;
		}
		else if (pl.rot == 2) {
			au = cv = -ks;
			bu += ((float)pl.mw - ctx->best_r) * inv;
			bv += ((float)pl.mh - ctx->best_r) * inv;
		}
		else {
			av = -ks;
			cu = ks;
			bu += ((float)pl.mh - ctx->best_r) * inv;
			bv += ro;
		}
		for (int r = 0; r < ctx->grot; r++) {
			float tau = -cu, tav = -cv, tbu = 1.0f - bv;
			cu = au;
			cv = av;
			bv = bu;
			au = tau;
			av = tav;
			bu = tbu;
		}
		for (int i = ctx->c_fstart[c]; i < ctx->c_fstart[c + 1]; i++) {
			const float *tp = ctx->tri_uv + i * 6;
			int16_t     *to = ctx->ta_out + ctx->c_faces[i] * 6;
			for (int k = 0; k < 3; k++) {
				float u = tp[k * 2], v = tp[k * 2 + 1];
				float fu      = fminf(fmaxf(au * u + av * v + bu, 0.0f), 1.0f);
				float fv      = fminf(fmaxf(cu * u + cv * v + bv, 0.0f), 1.0f);
				to[k * 2]     = (int16_t)((1.0f - fu) * 32767.0f);
				to[k * 2 + 1] = (int16_t)(fv * 32767.0f);
			}
		}
	}
}

void util_uv_unwrap_run(raw_mesh_t *mesh) {
	double t = iron_time();

	int       vertex_count = mesh->posa->length / 4;
	int       index_count  = mesh->inda->length;
	uint32_t *indices      = mesh->inda->buffer;
	int       face_count   = index_count / 3;
	int       fc           = face_count > 0 ? face_count : 1;
	int       nthreads     = face_count >= 16384 ? iron_hardware_threads() : 1;
	nthreads               = nthreads < 1 ? 1 : (nthreads > UV_MAX_THREADS ? UV_MAX_THREADS : nthreads);

	float        *pa       = (float *)malloc(sizeof(float) * (vertex_count > 0 ? vertex_count * 3 : 1));
	float        *fnormals = (float *)malloc(sizeof(float) * fc * 3);
	float        *fareas   = (float *)malloc(sizeof(float) * fc);
	uv_norm_ctx_t nctx     = {mesh->posa->buffer, indices, pa, fnormals, fareas, vertex_count, face_count};
	uv_parallel(nthreads, uv_norm_v_worker, &nctx);
	uv_parallel(nthreads, uv_norm_f_worker, &nctx);

	// Deduplicate vertex positions into canonical IDs
	uint32_t        pos_cap = uv_next_pow2((uint32_t)(vertex_count * 2 + 8)), pos_mask = pos_cap - 1;
	uv_pos_entry_t *pos_map     = (uv_pos_entry_t *)calloc(pos_cap, sizeof(uv_pos_entry_t));
	int            *vert_canon  = (int *)malloc(sizeof(int) * (vertex_count > 0 ? vertex_count : 1));
	int             canon_count = 0;
	for (int i = 0; i < vertex_count; i++) {
		int16_t  x = mesh->posa->buffer[i * 4], y = mesh->posa->buffer[i * 4 + 1], z = mesh->posa->buffer[i * 4 + 2];
		uint32_t h = uv_hash_pos(x, y, z) & pos_mask;
		while (true) {
			if (pos_map[h].id == 0) {
				pos_map[h]    = (uv_pos_entry_t){x, y, z, canon_count + 1};
				vert_canon[i] = canon_count++;
				break;
			}
			if (pos_map[h].x == x && pos_map[h].y == y && pos_map[h].z == z) {
				vert_canon[i] = pos_map[h].id - 1;
				break;
			}
			h = (h + 1) & pos_mask;
		}
	}
	free(pos_map);

	// Cache-friendly vertex-bucket face adjacency with recycled active-frontier edge pool
	int  cc_v   = canon_count > 0 ? canon_count : 1;
	int *v_head = (int *)malloc(sizeof(int) * cc_v);
	memset(v_head, -1, sizeof(int) * cc_v);
	int             pool_cap = face_count / 4 + 1024, pool_n = 0, free_head = -1;
	uv_edge_node_t *pool     = (uv_edge_node_t *)malloc(sizeof(uv_edge_node_t) * pool_cap);
	int            *face_adj = (int *)malloc(sizeof(int) * fc * 3);
	memset(face_adj, -1, sizeof(int) * fc * 3);

	for (int f = 0; f < face_count; f++) {
		int cvs[3] = {vert_canon[indices[f * 3]], vert_canon[indices[f * 3 + 1]], vert_canon[indices[f * 3 + 2]]};
		for (int e = 0; e < 3; e++) {
			int c0 = cvs[e], c1 = cvs[(e + 1) % 3];
			if (c0 == c1) {
				continue;
			}
			int  ea = c0 < c1 ? c0 : c1, eb = c0 < c1 ? c1 : c0;
			int *pp  = &v_head[ea];
			bool hit = false;
			while (*pp != -1) {
				int idx = *pp;
				if (pool[idx].eb == eb) {
					int packed                                 = pool[idx].fe;
					face_adj[(packed >> 2) * 3 + (packed & 3)] = f;
					face_adj[f * 3 + e]                        = packed >> 2;
					*pp                                        = pool[idx].next;
					pool[idx].next                             = free_head;
					free_head                                  = idx;
					hit                                        = true;
					break;
				}
				pp = &pool[idx].next;
			}
			if (!hit) {
				int idx;
				if (free_head != -1) {
					idx       = free_head;
					free_head = pool[idx].next;
				}
				else {
					if (pool_n >= pool_cap) {
						pool = (uv_edge_node_t *)realloc(pool, sizeof(uv_edge_node_t) * (pool_cap = pool_cap * 2 + 1024));
					}
					idx = pool_n++;
				}
				pool[idx]  = (uv_edge_node_t){eb, (f << 2) | e, v_head[ea]};
				v_head[ea] = idx;
			}
		}
	}
	free(v_head);
	free(pool);

	// Grow charts via BFS with area-weighted running normal bounded by angle_cos from seed
	int  *chart_id    = (int *)malloc(sizeof(int) * fc);
	int   chart_count = 0;
	float angle_cos   = cosf(util_uv_unwrap_angle * 3.14159265f / 180.0f);
	int  *queue       = (int *)malloc(sizeof(int) * fc);
	memset(chart_id, -1, sizeof(int) * face_count);

	for (int f = 0; f < face_count; f++) {
		if (chart_id[f] != -1 || fareas[f] == 0.0f) {
			continue;
		}
		int   cid     = chart_count++;
		float seed_nx = fnormals[f * 3], seed_ny = fnormals[f * 3 + 1], seed_nz = fnormals[f * 3 + 2];
		float sum_nx = seed_nx * fareas[f], sum_ny = seed_ny * fareas[f], sum_nz = seed_nz * fareas[f];
		float avg_nx = seed_nx, avg_ny = seed_ny, avg_nz = seed_nz;

		chart_id[f] = cid;
		int head = 0, tail = 0;
		queue[tail++] = f;
		while (head < tail) {
			int cf = queue[head++];
			for (int s = 0; s < 3; s++) {
				int nf = face_adj[cf * 3 + s];
				if (nf == -1 || chart_id[nf] != -1 || fareas[nf] == 0.0f) {
					continue;
				}
				float fnx = fnormals[nf * 3], fny = fnormals[nf * 3 + 1], fnz = fnormals[nf * 3 + 2];
				if (avg_nx * fnx + avg_ny * fny + avg_nz * fnz < angle_cos) {
					continue;
				}
				float nx = sum_nx + fnx * fareas[nf], ny = sum_ny + fny * fareas[nf], nz = sum_nz + fnz * fareas[nf];
				float nl = sqrtf(nx * nx + ny * ny + nz * nz);
				if (nl > 1e-12f && (seed_nx * nx + seed_ny * ny + seed_nz * nz) >= angle_cos * nl) {
					sum_nx        = nx;
					sum_ny        = ny;
					sum_nz        = nz;
					avg_nx        = nx / nl;
					avg_ny        = ny / nl;
					avg_nz        = nz / nl;
					chart_id[nf]  = cid;
					queue[tail++] = nf;
				}
			}
		}
	}
	free(queue);

	// Absorb tiny 1-4 face seam orphans into best-aligned neighboring chart
	if (chart_count > 1) {
		int   *c_cnt = (int *)calloc(chart_count, sizeof(int));
		float *c_n   = (float *)calloc(chart_count * 3, sizeof(float));
		for (int f = 0; f < face_count; f++) {
			int c = chart_id[f];
			if (c >= 0) {
				c_cnt[c]++;
				c_n[c * 3] += fnormals[f * 3];
				c_n[c * 3 + 1] += fnormals[f * 3 + 1];
				c_n[c * 3 + 2] += fnormals[f * 3 + 2];
			}
		}
		for (int c = 0; c < chart_count; c++) {
			float l = sqrtf(c_n[c * 3] * c_n[c * 3] + c_n[c * 3 + 1] * c_n[c * 3 + 1] + c_n[c * 3 + 2] * c_n[c * 3 + 2]);
			if (l > 1e-10f) {
				c_n[c * 3] /= l;
				c_n[c * 3 + 1] /= l;
				c_n[c * 3 + 2] /= l;
			}
		}
		float merge_cos = cosf(fminf(util_uv_unwrap_angle + 15.0f, 80.0f) * 3.14159265f / 180.0f);
		for (int f = 0; f < face_count; f++) {
			int c = chart_id[f];
			if (c < 0 || c_cnt[c] > 4) {
				continue;
			}
			int   best_c   = -1;
			float best_dot = merge_cos;
			for (int s = 0; s < 3; s++) {
				int nf = face_adj[f * 3 + s], nc = nf != -1 ? chart_id[nf] : -1;
				if (nc < 0 || nc == c || c_cnt[nc] <= c_cnt[c]) {
					continue;
				}
				float d = fnormals[f * 3] * c_n[nc * 3] + fnormals[f * 3 + 1] * c_n[nc * 3 + 1] + fnormals[f * 3 + 2] * c_n[nc * 3 + 2];
				if (d > best_dot) {
					best_dot = d;
					best_c   = nc;
				}
			}
			if (best_c >= 0) {
				chart_id[f] = best_c;
			}
		}
		free(c_cnt);
		free(c_n);
	}

	if (chart_count > 0) {
		chart_count = uv_split_folded(indices, pa, fnormals, face_adj, vert_canon, face_count, chart_id, chart_count, nthreads);
	}
	free(face_adj);
	free(vert_canon);

	// Deterministic chart compaction in face order
	int *remap = (int *)malloc(sizeof(int) * (chart_count > 0 ? chart_count : 1));
	for (int c = 0; c < chart_count; c++) {
		remap[c] = -1;
	}
	int new_count = 0;
	for (int f = 0; f < face_count; f++) {
		int c = chart_id[f];
		if (c >= 0) {
			if (remap[c] == -1) {
				remap[c] = new_count++;
			}
			chart_id[f] = remap[c];
		}
	}
	free(remap);
	chart_count = new_count;

	int    cc       = chart_count > 0 ? chart_count : 1;
	float *chart_n  = (float *)calloc(cc * 3, sizeof(float));
	int   *c_fstart = (int *)calloc(cc + 1, sizeof(int));
	for (int f = 0; f < face_count; f++) {
		int c = chart_id[f];
		if (c >= 0) {
			c_fstart[c + 1]++;
			chart_n[c * 3] += fnormals[f * 3];
			chart_n[c * 3 + 1] += fnormals[f * 3 + 1];
			chart_n[c * 3 + 2] += fnormals[f * 3 + 2];
		}
	}
	free(fnormals);
	for (int c = 0; c < chart_count; c++) {
		c_fstart[c + 1] += c_fstart[c];
	}
	int *c_faces = (int *)malloc(sizeof(int) * fc);
	int *c_fill  = (int *)malloc(sizeof(int) * cc);
	memcpy(c_fill, c_fstart, sizeof(int) * cc);
	for (int f = 0; f < face_count; f++) {
		if (chart_id[f] >= 0) {
			c_faces[c_fill[chart_id[f]]++] = f;
		}
	}
	free(c_fill);

	float *tri_uv        = (float *)malloc(sizeof(float) * fc * 6);
	float *chart_w       = (float *)calloc(cc, sizeof(float));
	float *chart_h       = (float *)calloc(cc, sizeof(float));
	float *chart_uv_area = (float *)calloc(cc, sizeof(float));

	uv_hull_ctx_t hctx = {indices, pa, fareas, chart_n, c_fstart, c_faces, tri_uv, chart_w, chart_h, chart_uv_area, chart_count, 0};
	uv_parallel(chart_count >= 2 ? nthreads : 1, uv_hull_worker, &hctx);

	float  total_uv_area = 0.0f, max_dim_all = 1e-6f;
	double sum_perim = 0.0;
	for (int c = 0; c < chart_count; c++) {
		total_uv_area += chart_uv_area[c];
		max_dim_all = fmaxf(max_dim_all, fmaxf(chart_w[c], chart_h[c]));
		sum_perim += (double)(chart_w[c] + chart_h[c]);
	}
	free(chart_uv_area);
	free(chart_n);
	free(fareas);

	uv_sort_t *chart_sort = (uv_sort_t *)malloc(sizeof(uv_sort_t) * cc);
	for (int c = 0; c < chart_count; c++) {
		chart_sort[c] = (uv_sort_t){chart_w[c] * chart_h[c], c};
	}
	qsort(chart_sort, chart_count, sizeof(uv_sort_t), uv_sort_cmp);
	int *chart_order = (int *)malloc(sizeof(int) * cc);
	for (int i = 0; i < chart_count; i++) {
		chart_order[i] = chart_sort[i].id;
	}
	free(chart_sort);

	float       margin = util_uv_unwrap_margin;
	uv_place_t *place  = (uv_place_t *)calloc(cc, sizeof(uv_place_t));
	float       best_s = 0.0f, best_r = 0.0f, best_eff = 0.0f;
	int         best_norm = 1;

	if (chart_count == 1) {
		best_s   = fmaxf((1.0f - margin) / max_dim_all, 0.0f);
		best_r   = margin * 0.5f;
		place[0] = (uv_place_t){best_r, best_r, 5, 1, 1};
	}
	else if (chart_count > 1) {
		uint64_t (*atlas)[UV_ATLAS_WORDS] = (uint64_t (*)[UV_ATLAS_WORDS])malloc(sizeof(uint64_t) * UV_ATLAS_H_MAX * UV_ATLAS_WORDS);
		int        *row_run               = (int *)malloc(sizeof(int) * UV_ATLAS_H_MAX);
		int        *row_run4              = (int *)malloc(sizeof(int) * UV_ATLAS_H_MAX);
		uint64_t   *rot_buf               = (uint64_t *)malloc(sizeof(uint64_t) * 3 * UV_ATLAS_H_MAX * UV_ATLAS_WORDS);
		int        *rem_list              = (int *)malloc(sizeof(int) * cc);
		uv_place_t *tmp_place             = (uv_place_t *)malloc(sizeof(uv_place_t) * cc);

		double a2 = (double)total_uv_area / 0.72, a1 = sum_perim * margin * 0.70, a0 = (double)chart_count * margin * margin;
		float  hi_dim = fmaxf((1.0f - margin) / max_dim_all, 0.0f);
		double scale  = (a0 < 0.98 && a2 > 1e-12) ? ((-a1 + sqrt(a1 * a1 + 4.0 * a2 * (1.0 - a0))) / (2.0 * a2)) : (double)hi_dim * 0.05;
		if (scale > hi_dim) {
			scale = hi_dim;
		}

		float s_cells = (float)scale * UV_ATLAS_W, r_cells = margin * 0.5f * UV_ATLAS_W;
		float s_max = fmaxf((UV_ATLAS_W - 2.0f * r_cells) / max_dim_all, 0.0f);

		for (int attempt = 0; attempt < 3; attempt++) {
			if (s_cells > s_max) {
				s_cells = s_max;
			}
			if (s_cells <= 0.0f) {
				break;
			}
			int h = uv_pack_strip(chart_count, chart_order, tri_uv, c_fstart, chart_w, chart_h, s_cells, r_cells, nthreads, atlas, row_run, row_run4, rot_buf,
			                      rem_list, tmp_place);
			if (h == 0) {
				s_cells *= 0.65f;
				continue;
			}
			int   norm = h > UV_ATLAS_W ? h : UV_ATLAS_W;
			float eff  = s_cells / (float)norm;
			if (eff > best_eff) {
				best_eff  = eff;
				best_s    = s_cells;
				best_r    = r_cells;
				best_norm = norm;
				memcpy(place, tmp_place, sizeof(uv_place_t) * chart_count);
			}
			if ((h <= UV_ATLAS_W + (attempt >= 1 ? 16 : 0) && h >= UV_ATLAS_W - (attempt >= 1 ? 24 : 8)) || (h <= UV_ATLAS_W && s_cells >= s_max * 0.999f)) {
				break;
			}
			float ratio = sqrtf((float)(UV_ATLAS_W - 2) / (float)h);
			s_cells *= fminf(fmaxf(ratio, 0.60f), 1.35f);
		}

		free(atlas);
		free(row_run);
		free(row_run4);
		free(rot_buf);
		free(rem_list);
		free(tmp_place);
	}
	free(chart_order);

	int       out_v_count = index_count;
	int       oc          = out_v_count > 0 ? out_v_count : 1;
	int16_t  *pa_out      = (int16_t *)malloc(sizeof(int16_t) * oc * 4);
	int16_t  *na_out      = (int16_t *)malloc(sizeof(int16_t) * oc * 2);
	int16_t  *ta_out      = (int16_t *)calloc(oc * 2, sizeof(int16_t));
	uint32_t *ia_out      = (uint32_t *)malloc(sizeof(uint32_t) * oc);

	uv_out_ctx_t octx = {mesh->posa->buffer,
	                     mesh->nora->buffer,
	                     indices,
	                     pa_out,
	                     na_out,
	                     ta_out,
	                     ia_out,
	                     tri_uv,
	                     chart_w,
	                     c_fstart,
	                     c_faces,
	                     place,
	                     out_v_count,
	                     chart_count,
	                     util_uv_unwrap_rotation & 3,
	                     best_s,
	                     best_r,
	                     1.0f / (float)best_norm,
	                     0};
	uv_parallel(nthreads, uv_out_worker, &octx);

	free(tri_uv);
	free(c_fstart);
	free(c_faces);
	free(place);
	free(chart_w);
	free(chart_h);
	free(chart_id);
	free(pa);

	free(mesh->posa->buffer);
	free(mesh->nora->buffer);
	free(mesh->inda->buffer);

	mesh->posa->buffer   = pa_out;
	mesh->posa->length   = out_v_count * 4;
	mesh->posa->capacity = out_v_count * 4;
	mesh->nora->buffer   = na_out;
	mesh->nora->length   = out_v_count * 2;
	mesh->nora->capacity = out_v_count * 2;
	if (mesh->texa == NULL) {
		mesh->texa = (i16_array_t *)calloc(1, sizeof(i16_array_t));
	}
	else {
		free(mesh->texa->buffer);
	}
	mesh->texa->buffer   = ta_out;
	mesh->texa->length   = out_v_count * 2;
	mesh->texa->capacity = out_v_count * 2;
	mesh->inda->buffer   = ia_out;
	mesh->inda->length   = out_v_count;
	mesh->inda->capacity = out_v_count;
	mesh->vertex_count   = out_v_count;
	mesh->index_count    = out_v_count;

	iron_log("Unwrapped in %fs\n", iron_time() - t);
}
