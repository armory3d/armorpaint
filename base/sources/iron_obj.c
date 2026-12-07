#include "iron_obj.h"

#include "iron_array.h"
#include "iron_math.h"
#include "iron_string.h"
#include "iron_system.h"
#include "iron_thread.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(_M_X64)
#include <emmintrin.h>
static inline void obj_pool_pause(void) {
	_mm_pause();
}
#elif defined(__x86_64__)
static inline void obj_pool_pause(void) {
	__asm__ __volatile__("pause");
}
#elif defined(__aarch64__)
static inline void obj_pool_pause(void) {
	__asm__ __volatile__("yield");
}
#else
static inline void obj_pool_pause(void) {}
#endif

#define OBJ_MAX_THREADS     16
#define OBJ_MAX_TASKS       32
#define OBJ_MIN_PAR_BYTES   131072
#define OBJ_MIN_PAR_CORNERS 16384
#define OBJ_MAX_BUCKETS     128
#define OBJ_SLAB_ITEMS      127
#define OBJ_ARENA_SLABS     128

typedef struct {
	int16_t x, y, z;
} obj_i16x3_t;
typedef struct {
	int16_t u, v;
} obj_i16x2_t;
typedef struct {
	uint64_t p;
	uint32_t q, t;
} obj_pvert_t;
typedef struct {
	uint64_t start, end;
	bool     has_next;
} obj_span_t;
typedef struct {
	uint64_t line_off;
	uint32_t out_pos, out_uv, out_nor, reserved;
} obj_ngon_t;

#define OBJ_BUF(T)         \
	struct {               \
		T       *data;     \
		uint32_t len, cap; \
	}

typedef struct {
	OBJ_BUF(float) v_buf;
	OBJ_BUF(float) vt_buf;
	OBJ_BUF(obj_i16x2_t) vt_q_buf;
	OBJ_BUF(obj_i16x3_t) vn_buf;
	OBJ_BUF(int32_t) f_pos;
	OBJ_BUF(int32_t) f_uv;
	OBJ_BUF(int32_t) f_nor;
	OBJ_BUF(int32_t) quads;
	OBJ_BUF(obj_ngon_t) ngons;
	bool saw_zero_uv;
	bool has_name;
	char name[256];
} obj_chunk_t;

typedef struct obj_slab {
	struct obj_slab *next;
	uint32_t         count, pad;
	obj_pvert_t      items[OBJ_SLAB_ITEMS];
} obj_slab_t;

typedef struct obj_arena_blk {
	struct obj_arena_blk *next;
	obj_slab_t            slabs[OBJ_ARENA_SLABS];
} obj_arena_blk_t;

typedef struct {
	obj_arena_blk_t *head, *cur;
	uint32_t         used;
} obj_arena_t;

static OBJ_BUF(float) pos_temp;
static OBJ_BUF(float) uv_temp;
static OBJ_BUF(obj_i16x2_t) uv_q_temp;
static OBJ_BUF(obj_i16x3_t) nor_temp;
static char str[256];

static const uint8_t *cached_bytes = NULL;
static size_t         cached_len   = 0;
static char           cached_split = 0;
static obj_span_t    *cached_parts = NULL;
static uint32_t       cached_count = 0;
static uint32_t       cached_idx   = 0;

void console_info(char *s);
bool obj_parse_y_to_z_up = true;

// ---- Generic grow & arena helpers ----

static void obj_grow(void **data, uint32_t *cap, uint32_t need, size_t elem) {
	uint64_t c = *cap ? (*cap < 65536 ? (uint64_t)*cap * 2 : (uint64_t)*cap + (uint64_t)*cap / 2) : 4096;
	if (c > UINT32_MAX) {
		c = UINT32_MAX;
	}
	if (c < need) {
		c = need;
	}
	*data = realloc(*data, (size_t)c * elem);
	*cap  = (uint32_t)c;
}

#define OBJ_ENSURE(b, extra)                                                              \
	do {                                                                                  \
		if ((b).len + (extra) > (b).cap)                                                  \
			obj_grow((void **)&(b).data, &(b).cap, (b).len + (extra), sizeof(*(b).data)); \
	} while (0)
#define OBJ_ENSURE_EST(b, extra, est)                                                                       \
	do {                                                                                                    \
		if ((b).len + (extra) > (b).cap)                                                                    \
			obj_grow((void **)&(b).data, &(b).cap, (b).cap ? (b).len + (extra) : (est), sizeof(*(b).data)); \
	} while (0)
#define OBJ_FREE(b)            \
	do {                       \
		free((b).data);        \
		(b).data = NULL;       \
		(b).len = (b).cap = 0; \
	} while (0)

static obj_slab_t *obj_arena_slab(obj_arena_t *a) {
	if (a->cur == NULL || a->used >= OBJ_ARENA_SLABS) {
		obj_arena_blk_t *blk = malloc(sizeof(obj_arena_blk_t));
		blk->next            = NULL;
		if (a->cur) {
			a->cur->next = blk;
		}
		else {
			a->head = blk;
		}
		a->cur  = blk;
		a->used = 0;
	}
	obj_slab_t *s = &a->cur->slabs[a->used++];
	s->next       = NULL;
	s->count      = 0;
	return s;
}

static void obj_arena_free(obj_arena_t *a) {
	for (obj_arena_blk_t *b = a->head, *next; b; b = next) {
		next = b->next;
		free(b);
	}
	a->head = a->cur = NULL;
	a->used          = 0;
}

static void free_temp_buffers(void) {
	OBJ_FREE(pos_temp);
	OBJ_FREE(uv_temp);
	OBJ_FREE(uv_q_temp);
	OBJ_FREE(nor_temp);
	free(cached_parts);
	cached_parts = NULL;
	cached_count = cached_idx = 0;
	cached_bytes              = NULL;
	cached_len                = 0;
}

// ---- Scoped worker pool (matches iron_physics_sim.c pattern) ----

typedef void (*obj_fn_t)(void *ctx, int tid, int nthreads);

typedef struct obj_pool {
	obj_fn_t         fn;
	void            *ctx;
	int              size;
	volatile int32_t gen, done;
	iron_thread_t    handles[OBJ_MAX_THREADS];
} obj_pool_t;

typedef struct {
	obj_pool_t *pool;
	int         id;
} obj_warg_t;

static void obj_pool_worker(void *param) {
	obj_warg_t *a    = param;
	obj_pool_t *p    = a->pool;
	int         id   = a->id;
	int32_t     seen = 0;
	for (;;) {
		while (p->gen == seen) {
			obj_pool_pause();
		}
		iron_atomic_compare_exchange(&p->gen, seen, seen);
		seen = p->gen;
		if (p->fn == NULL) {
			return;
		}
		p->fn(p->ctx, id, p->size);
		iron_atomic_increment(&p->done);
	}
}

static void obj_pool_start(obj_pool_t *p, obj_warg_t *args, int threads) {
	p->fn   = NULL;
	p->ctx  = NULL;
	p->size = threads;
	p->gen  = 0;
	p->done = 0;
	for (int i = 1; i < threads; ++i) {
		args[i] = (obj_warg_t){p, i};
		iron_thread_init(&p->handles[i], obj_pool_worker, &args[i]);
	}
}

static void obj_pool_run(obj_pool_t *p, obj_fn_t fn, void *ctx) {
	if (p->size <= 1) {
		fn(ctx, 0, 1);
		return;
	}
	p->fn   = fn;
	p->ctx  = ctx;
	p->done = 0;
	iron_atomic_increment(&p->gen);
	fn(ctx, 0, p->size);
	while (p->done < p->size - 1) {
		obj_pool_pause();
	}
	iron_atomic_compare_exchange(&p->done, 0, 0);
}

static void obj_pool_stop(obj_pool_t *p) {
	if (p->size <= 1) {
		return;
	}
	p->fn = NULL;
	iron_atomic_increment(&p->gen);
	for (int i = 1; i < p->size; ++i) {
		iron_thread_wait_and_destroy(&p->handles[i]);
	}
	p->size = 1;
}

// ---- Fast inline parsing primitives ----

static const double pow10_neg_d[20] = {
    1e0, 1e-1, 1e-2, 1e-3, 1e-4, 1e-5, 1e-6, 1e-7, 1e-8, 1e-9, 1e-10, 1e-11, 1e-12, 1e-13, 1e-14, 1e-15, 1e-16, 1e-17, 1e-18, 1e-19,
};

static float obj_parse_float_slow(const uint8_t **pp, const uint8_t *end) {
	const uint8_t *p   = *pp;
	bool           neg = (p < end && *p == '-');
	if (neg || (p < end && *p == '+')) {
		p++;
	}
	uint64_t val  = 0;
	int      dig  = 0;
	int      frac = 0;
	uint32_t d;
	while (p < end && (d = (uint32_t)(*p - '0')) <= 9) {
		if (dig < 18) {
			val = val * 10 + d;
			dig++;
		}
		p++;
	}
	if (p < end && *p == '.') {
		p++;
		while (p < end && (d = (uint32_t)(*p - '0')) <= 9) {
			if (dig < 18) {
				val = val * 10 + d;
				dig++;
				frac++;
			}
			p++;
		}
	}
	double res = (double)val * pow10_neg_d[frac < 20 ? frac : 19];
	if (p < end && (*p == 'e' || *p == 'E')) {
		p++;
		bool eneg = (p < end && *p == '-');
		if (eneg || (p < end && *p == '+')) {
			p++;
		}
		int exp = 0;
		while (p < end && (d = (uint32_t)(*p - '0')) <= 9) {
			exp = exp * 10 + (int)d;
			p++;
		}
		double p10 = 1.0, base = 10.0;
		for (int e = exp; e > 0; e >>= 1) {
			if (e & 1) {
				p10 *= base;
			}
			base *= base;
		}
		res = eneg ? res / p10 : res * p10;
	}
	*pp = p;
	return neg ? -(float)res : (float)res;
}

static inline float obj_parse_float(const uint8_t **pp, const uint8_t *safe_end, const uint8_t *end) {
	const uint8_t *p = *pp;
	if (p < safe_end) {
		const uint8_t *start = p;
		bool           neg   = (*p == '-');
		if (neg) {
			p++;
		}
		uint64_t val = 0;
		uint32_t d;
		while ((d = (uint32_t)(*p - '0')) <= 9) {
			val = val * 10 + d;
			p++;
		}
		int frac = 0;
		if (*p == '.') {
			p++;
			const uint8_t *fs = p;
			uint32_t       d0 = (uint32_t)(p[0] - '0');
			uint32_t       d1 = (uint32_t)(p[1] - '0');
			uint32_t       d2 = (uint32_t)(p[2] - '0');
			uint32_t       d3 = (uint32_t)(p[3] - '0');
			if ((d0 <= 9) & (d1 <= 9) & (d2 <= 9) & (d3 <= 9)) {
				val = val * 10000 + (d0 * 1000 + d1 * 100 + d2 * 10 + d3);
				p += 4;
				uint32_t d4 = (uint32_t)(p[0] - '0');
				uint32_t d5 = (uint32_t)(p[1] - '0');
				if ((d4 <= 9) & (d5 <= 9)) {
					val = val * 100 + (d4 * 10 + d5);
					p += 2;
				}
			}
			while ((d = (uint32_t)(*p - '0')) <= 9) {
				val = val * 10 + d;
				p++;
			}
			frac = (int)(p - fs);
		}
		uint8_t c = *p;
		if ((c == ' ' || c == '\n' || c == '\r' || c == '\t') && (size_t)(p - start) < 18 && frac < 20) {
			*pp       = p;
			float res = (float)((double)val * pow10_neg_d[frac]);
			return neg ? -res : res;
		}
	}
	return obj_parse_float_slow(pp, end);
}

static inline int32_t obj_parse_int(const uint8_t **pp, const uint8_t *end) {
	const uint8_t *p   = *pp;
	bool           neg = (p < end && *p == '-');
	if (neg) {
		p++;
	}
	uint32_t res = 0, d;
	while (p < end && (d = (uint32_t)(*p - '0')) <= 9) {
		res = res * 10 + d;
		p++;
	}
	*pp = p;
	return neg ? -(int32_t)res : (int32_t)res;
}

static inline bool parse_u32_nz(const uint8_t **pp, uint32_t *out) {
	const uint8_t *p = *pp;
	uint32_t       d = (uint32_t)(*p - '0');
	if (d > 9) {
		return false;
	}
	uint32_t res = d;
	p++;
	while ((d = (uint32_t)(*p - '0')) <= 9) {
		res = res * 10 + d;
		p++;
	}
	*pp  = p;
	*out = res;
	return true;
}

static inline bool parse_f_triple(const uint8_t **pp, uint32_t *v, uint32_t *u, uint32_t *n) {
	const uint8_t *p = *pp;
	if (!parse_u32_nz(&p, v) || *p != '/') {
		return false;
	}
	p++;
	if (!parse_u32_nz(&p, u) || *p != '/') {
		return false;
	}
	p++;
	if (!parse_u32_nz(&p, n)) {
		return false;
	}
	*pp = p;
	return true;
}

static inline const uint8_t *skip_ws(const uint8_t *p, const uint8_t *end) {
	if (p < end && *p == ' ') {
		p++;
	}
	while (p < end && (*p == ' ' || *p == '\t')) {
		p++;
	}
	return p;
}

static inline const uint8_t *next_line_ptr(const uint8_t *p, const uint8_t *end) {
	if (p >= end) {
		return end;
	}
	if (*p == '\n') {
		return p + 1;
	}
	if (*p == '\r' && p + 1 < end && p[1] == '\n') {
		return p + 2;
	}
	const uint8_t *nl = memchr(p, '\n', (size_t)(end - p));
	return nl ? nl + 1 : end;
}

static inline obj_i16x2_t quantize_uv(float u, float v) {
	if (u > 1.0f) {
		u -= (int)u;
	}
	if (v > 1.0f) {
		v -= (int)v;
	}
	return (obj_i16x2_t){(int16_t)(int)(u * 32767), (int16_t)(int)((1.0 - v) * 32767)};
}

// ---- Geometry helpers ----

static inline bool pnpoly(float v0x, float v0y, float v1x, float v1y, float v2x, float v2y, float px, float py) {
	bool c = false;
	if (((v0y > py) != (v2y > py)) && (px < (v2x - v0x) * (py - v0y) / (v2y - v0y) + v0x))
		c = !c;
	if (((v1y > py) != (v0y > py)) && (px < (v0x - v1x) * (py - v1y) / (v0y - v1y) + v1x))
		c = !c;
	if (((v2y > py) != (v1y > py)) && (px < (v1x - v2x) * (py - v2y) / (v1y - v2y) + v2x))
		c = !c;
	return c;
}

static inline void calc_normal_f3(float ax, float ay, float az, float bx, float by, float bz, float cx, float cy, float cz, float *ox, float *oy, float *oz) {
	float cbx = cx - bx, cby = cy - by, cbz = cz - bz;
	float abx = ax - bx, aby = ay - by, abz = az - bz;
	float nx = cby * abz - cbz * aby, ny = cbz * abx - cbx * abz, nz = cbx * aby - cby * abx;
	float len = sqrtf(nx * nx + ny * ny + nz * nz);
	if (len > 0.0f) {
		float inv = 1.0f / len;
		nx *= inv;
		ny *= inv;
		nz *= inv;
	}
	*ox = nx;
	*oy = ny;
	*oz = nz;
}

static inline bool quad_diagonal_valid(const float *pos_buf, int i0, int i1, int i2, int i3) {
	const float *p0 = pos_buf + (size_t)i0 * 3, *p1 = pos_buf + (size_t)i1 * 3;
	const float *p2 = pos_buf + (size_t)i2 * 3, *p3 = pos_buf + (size_t)i3 * 3;
	float        dx = p2[0] - p0[0], dy = p2[1] - p0[1], dz = p2[2] - p0[2];
	float        e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
	float        e3x = p3[0] - p0[0], e3y = p3[1] - p0[1], e3z = p3[2] - p0[2];
	float        c1x = dy * e1z - dz * e1y, c1y = dz * e1x - dx * e1z, c1z = dx * e1y - dy * e1x;
	float        c3x = dy * e3z - dz * e3y, c3y = dz * e3x - dx * e3z, c3z = dx * e3y - dy * e3x;
	return (c1x * c3x + c1y * c3y + c1z * c3z) <= 0.0f;
}

// ---- Phase 0: Parallel part-boundary index ----

typedef struct {
	uint64_t pos;
	uint8_t  kind;
} obj_ev_t;

typedef struct {
	const uint8_t   *bytes;
	char             split_code;
	int              ntasks;
	volatile int32_t next;
	uint64_t         starts[OBJ_MAX_TASKS + 1];
	OBJ_BUF(obj_ev_t) events[OBJ_MAX_TASKS];
} obj_scan_ctx_t;

static void obj_scan_worker(void *vctx, int tid, int nthreads) {
	(void)tid;
	(void)nthreads;
	obj_scan_ctx_t *ctx = vctx;
	uint8_t         sc  = (uint8_t)ctx->split_code;
	for (;;) {
		int t = iron_atomic_increment(&ctx->next);
		if (t >= ctx->ntasks) {
			break;
		}
		const uint8_t *base   = ctx->bytes;
		const uint8_t *p      = base + ctx->starts[t];
		const uint8_t *end    = base + ctx->starts[t + 1];
		bool           seen_f = true;
		bool           in_f   = false;
		uint8_t        skip   = 0;
		while (p < end) {
			uint8_t c0 = *p;
			if (c0 != skip) {
				if (c0 == sc) {
					OBJ_ENSURE(ctx->events[t], 1);
					ctx->events[t].data[ctx->events[t].len++] = (obj_ev_t){(uint64_t)(p - base), 1};
					in_f                                      = false;
					skip                                      = 0;
				}
				else if (c0 == 'v') {
					if (seen_f) {
						OBJ_ENSURE(ctx->events[t], 1);
						ctx->events[t].data[ctx->events[t].len++] = (obj_ev_t){(uint64_t)(p - base), 3};
						seen_f                                    = false;
					}
					in_f = false;
					skip = 'v';
				}
				else if (c0 == 'f') {
					if (!in_f) {
						OBJ_ENSURE(ctx->events[t], 1);
						ctx->events[t].data[ctx->events[t].len++] = (obj_ev_t){(uint64_t)(p - base), 2};
						in_f                                      = true;
					}
					seen_f = true;
					skip   = 'f';
				}
			}
			const uint8_t *nl = memchr(p, '\n', (size_t)(end - p));
			if (!nl) {
				break;
			}
			p = nl + 1;
		}
	}
}

static void obj_build_part_index(obj_pool_t *pool, const uint8_t *bytes, size_t len, char split_code) {
	int ntasks = pool->size * 2;
	if (ntasks > OBJ_MAX_TASKS) {
		ntasks = OBJ_MAX_TASKS;
	}
	obj_scan_ctx_t ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.bytes      = bytes;
	ctx.split_code = split_code;
	ctx.ntasks     = ntasks;
	for (int t = 1; t < ntasks; ++t) {
		size_t         off = (size_t)((uint64_t)len * t / ntasks);
		const uint8_t *nl  = off < len ? memchr(bytes + off, '\n', len - off) : NULL;
		off                = nl ? (size_t)(nl - bytes) + 1 : len;
		ctx.starts[t]      = off < ctx.starts[t - 1] ? ctx.starts[t - 1] : off;
	}
	ctx.starts[ntasks] = len;

	obj_pool_run(pool, obj_scan_worker, &ctx);

	OBJ_BUF(obj_span_t) parts = {0};
	uint64_t cur_start        = 0;
	bool     reading_obj = false, reading_faces = false;
	for (int t = 0; t < ntasks; ++t) {
		for (uint32_t i = 0; i < ctx.events[t].len; ++i) {
			uint8_t  k   = ctx.events[t].data[i].kind;
			uint64_t pos = ctx.events[t].data[i].pos;
			if (reading_obj && reading_faces && (k == 3 || k == 1)) {
				OBJ_ENSURE(parts, 1);
				parts.data[parts.len++] = (obj_span_t){cur_start, pos, true};
				cur_start               = pos;
				reading_obj             = (k == 1);
				reading_faces           = false;
			}
			else if (k == 1) {
				reading_obj = true;
			}
			else if (k == 2) {
				reading_faces = true;
			}
		}
		OBJ_FREE(ctx.events[t]);
	}
	OBJ_ENSURE(parts, 1);
	parts.data[parts.len++] = (obj_span_t){cur_start, len, false};

	cached_parts = parts.data;
	cached_count = parts.len;
	cached_idx   = 0;
	cached_bytes = bytes;
	cached_len   = len;
	cached_split = split_code;
}

// ---- Phase 1 & 2: Parallel parse, attribute merge, quad/ngon fixup & scale ----

typedef struct {
	const uint8_t   *bytes;
	uint64_t         starts[OBJ_MAX_TASKS + 1];
	uint32_t         v_off[OBJ_MAX_TASKS], vt_off[OBJ_MAX_TASKS], vn_off[OBJ_MAX_TASKS];
	uint32_t         corner_base[OBJ_MAX_TASKS + 1];
	obj_chunk_t     *chunks;
	int              ntasks;
	uint32_t         total_corners;
	char             split_code;
	bool             udim, has_uv, has_nor;
	volatile int32_t next;
	float            scale_pos[OBJ_MAX_THREADS];
	uint32_t         min_pi[OBJ_MAX_THREADS];
	uint32_t         max_pi[OBJ_MAX_THREADS];
} obj_part_ctx_t;

static int parse_face_tokens(const uint8_t **pp, const uint8_t *end, int32_t *va, int32_t *ua, int32_t *na, int *out_ui, int *out_ni) {
	const uint8_t *p  = *pp;
	int            vi = 0, ui = 0, ni = 0;
	while (p < end && *p != '\n' && *p != '\r' && vi < 512) {
		va[vi++] = obj_parse_int(&p, end) - 1;
		if (p < end && *p == '/') {
			p++;
			if (p < end && *p != '/' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
				ua[ui++] = obj_parse_int(&p, end) - 1;
			}
			if (p < end && *p == '/') {
				p++;
				if (p < end && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
					na[ni++] = obj_parse_int(&p, end) - 1;
				}
			}
		}
		p = skip_ws(p, end);
	}
	*pp     = p;
	*out_ui = ui;
	*out_ni = ni;
	return vi;
}

static const uint8_t *parse_face_general(obj_chunk_t *ch, const uint8_t *base, const uint8_t *p, const uint8_t *end) {
	const uint8_t *fstart = p;
	int32_t        va[512], ua[512], na[512];
	int            ui = 0, ni = 0;
	int            vi = parse_face_tokens(&p, end, va, ua, na, &ui, &ni);
	if (vi < 3) {
		return next_line_ptr(p, end);
	}
	if (vi <= 4) {
		uint32_t need = vi == 3 ? 3 : 6;
		if (vi == 4) {
			OBJ_ENSURE(ch->quads, 1);
			ch->quads.data[ch->quads.len++] = (int32_t)ch->f_pos.len;
		}
		OBJ_ENSURE(ch->f_pos, need);
		int32_t *po = ch->f_pos.data + ch->f_pos.len;
		po[0]       = va[0];
		po[1]       = va[1];
		po[2]       = va[2];
		if (vi == 4) {
			po[3] = va[0];
			po[4] = va[2];
			po[5] = va[3];
		}
		ch->f_pos.len += need;
		if (ui >= 3) {
			OBJ_ENSURE(ch->f_uv, need);
			int32_t *uo = ch->f_uv.data + ch->f_uv.len;
			uo[0]       = ua[0];
			uo[1]       = ua[1];
			uo[2]       = ua[2];
			if (ui == 4) {
				uo[3] = ua[0];
				uo[4] = ua[2];
				uo[5] = ua[3];
			}
			ch->f_uv.len += need;
			if (ua[0] == 0 && ua[1] == 0 && ua[2] == 0) {
				ch->saw_zero_uv = true;
			}
		}
		if (ni >= 3) {
			OBJ_ENSURE(ch->f_nor, need);
			int32_t *no = ch->f_nor.data + ch->f_nor.len;
			no[0]       = na[0];
			no[1]       = na[1];
			no[2]       = na[2];
			if (ni == 4) {
				no[3] = na[0];
				no[4] = na[2];
				no[5] = na[3];
			}
			ch->f_nor.len += need;
		}
	}
	else {
		uint32_t res = (uint32_t)(vi - 2) * 3;
		OBJ_ENSURE(ch->ngons, 1);
		ch->ngons.data[ch->ngons.len++] = (obj_ngon_t){(uint64_t)(fstart - base), ch->f_pos.len, ch->f_uv.len, ch->f_nor.len, res};
		OBJ_ENSURE(ch->f_pos, res);
		ch->f_pos.len += res;
		if (ui == vi) {
			OBJ_ENSURE(ch->f_uv, res);
			ch->f_uv.len += res;
		}
		if (ni == vi) {
			OBJ_ENSURE(ch->f_nor, res);
			ch->f_nor.len += res;
		}
	}
	return next_line_ptr(p, end);
}

static void obj_parse_worker(void *vctx, int tid, int nthreads) {
	(void)tid;
	(void)nthreads;
	obj_part_ctx_t *ctx = vctx;
	for (;;) {
		int t = iron_atomic_increment(&ctx->next);
		if (t >= ctx->ntasks) {
			break;
		}
		obj_chunk_t   *ch       = &ctx->chunks[t];
		const uint8_t *p        = ctx->bytes + ctx->starts[t];
		const uint8_t *end      = ctx->bytes + ctx->starts[t + 1];
		const uint8_t *safe_end = (end - p > 8) ? end - 8 : p;
		while (safe_end > p && safe_end[-1] != '\n') {
			safe_end--;
		}
		uint32_t cb  = (uint32_t)(end - p);
		uint32_t est = cb / 12 + 1024;
		while (p < end) {
			uint8_t c0 = *p++;
			if (c0 == 'f') {
				p = skip_ws(p, end);
				if (p < safe_end) {
					const uint8_t *fs = p;
					uint32_t       v[4], u[4], n[4];
					if (parse_f_triple(&p, &v[0], &u[0], &n[0]) && *p == ' ' && (++p, parse_f_triple(&p, &v[1], &u[1], &n[1])) && *p == ' ' &&
					    (++p, parse_f_triple(&p, &v[2], &u[2], &n[2]))) {
						int cnt = 0;
						if (*p == '\n' || *p == '\r') {
							cnt = 3;
						}
						else if (*p == ' ' && (++p, parse_f_triple(&p, &v[3], &u[3], &n[3])) && (*p == '\n' || *p == '\r')) {
							cnt = 4;
						}
						if (cnt > 0) {
							uint32_t need = cnt == 3 ? 3 : 6;
							if (cnt == 4) {
								OBJ_ENSURE(ch->quads, 1);
								ch->quads.data[ch->quads.len++] = (int32_t)ch->f_pos.len;
							}
							OBJ_ENSURE_EST(ch->f_pos, need, est);
							OBJ_ENSURE_EST(ch->f_uv, need, est);
							OBJ_ENSURE_EST(ch->f_nor, need, est);
							int32_t *po = ch->f_pos.data + ch->f_pos.len;
							int32_t *uo = ch->f_uv.data + ch->f_uv.len;
							int32_t *no = ch->f_nor.data + ch->f_nor.len;
							po[0]       = (int32_t)(v[0] - 1);
							po[1]       = (int32_t)(v[1] - 1);
							po[2]       = (int32_t)(v[2] - 1);
							uo[0]       = (int32_t)(u[0] - 1);
							uo[1]       = (int32_t)(u[1] - 1);
							uo[2]       = (int32_t)(u[2] - 1);
							no[0]       = (int32_t)(n[0] - 1);
							no[1]       = (int32_t)(n[1] - 1);
							no[2]       = (int32_t)(n[2] - 1);
							if (cnt == 4) {
								po[3] = po[0];
								po[4] = po[2];
								po[5] = (int32_t)(v[3] - 1);
								uo[3] = uo[0];
								uo[4] = uo[2];
								uo[5] = (int32_t)(u[3] - 1);
								no[3] = no[0];
								no[4] = no[2];
								no[5] = (int32_t)(n[3] - 1);
							}
							ch->f_pos.len += need;
							ch->f_uv.len += need;
							ch->f_nor.len += need;
							if ((u[0] | u[1] | u[2]) == 1) {
								ch->saw_zero_uv = true;
							}
							p = (*p == '\n') ? p + 1 : (p[1] == '\n' ? p + 2 : p + 1);
							continue;
						}
					}
					p = parse_face_general(ch, ctx->bytes, fs, end);
					continue;
				}
				p = parse_face_general(ch, ctx->bytes, p, end);
				continue;
			}
			else if (c0 == 'v' && p < end) {
				uint8_t c1 = *p++;
				if (c1 == ' ') {
					p       = skip_ws(p, end);
					float x = obj_parse_float(&p, safe_end, end);
					p       = skip_ws(p, end);
					float y = obj_parse_float(&p, safe_end, end);
					p       = skip_ws(p, end);
					float z = obj_parse_float(&p, safe_end, end);
					OBJ_ENSURE_EST(ch->v_buf, 3, est);
					float *o = ch->v_buf.data + ch->v_buf.len;
					o[0]     = x;
					o[1]     = y;
					o[2]     = z;
					ch->v_buf.len += 3;
				}
				else if (c1 == 't') {
					p       = skip_ws(p, end);
					float u = obj_parse_float(&p, safe_end, end);
					p       = skip_ws(p, end);
					float v = obj_parse_float(&p, safe_end, end);
					if (ctx->udim) {
						OBJ_ENSURE(ch->vt_buf, 2);
						ch->vt_buf.data[ch->vt_buf.len++] = u;
						ch->vt_buf.data[ch->vt_buf.len++] = v;
					}
					else {
						OBJ_ENSURE_EST(ch->vt_q_buf, 1, cb / 20 + 1024);
						ch->vt_q_buf.data[ch->vt_q_buf.len++] = quantize_uv(u, v);
					}
				}
				else if (c1 == 'n') {
					p        = skip_ws(p, end);
					float nx = obj_parse_float(&p, safe_end, end);
					p        = skip_ws(p, end);
					float ny = obj_parse_float(&p, safe_end, end);
					p        = skip_ws(p, end);
					float nz = obj_parse_float(&p, safe_end, end);
					OBJ_ENSURE_EST(ch->vn_buf, 1, cb / 24 + 1024);
					ch->vn_buf.data[ch->vn_buf.len++] = (obj_i16x3_t){(int16_t)(int)(nx * 32767), (int16_t)(int)(ny * 32767), (int16_t)(int)(nz * 32767)};
				}
			}
			else if (c0 == (uint8_t)ctx->split_code) {
				if (ctx->split_code == 'u') {
					p = p + 5 < end ? p + 5 : end;
				}
				p                  = skip_ws(p, end);
				const uint8_t *beg = p;
				while (p < end && *p != '\n' && *p != '\r' && *p != ' ' && *p != '\t') {
					p++;
				}
				size_t nl = (size_t)(p - beg);
				if (nl >= sizeof(ch->name)) {
					nl = sizeof(ch->name) - 1;
				}
				memcpy(ch->name, beg, nl);
				ch->name[nl] = '\0';
				ch->has_name = true;
			}
			else if (c0 == '\n') {
				continue;
			}
			p = next_line_ptr(p, end);
		}
	}
}

static void obj_merge_attr_worker(void *vctx, int tid, int nthreads) {
	(void)tid;
	(void)nthreads;
	obj_part_ctx_t *ctx = vctx;
	for (;;) {
		int t = iron_atomic_increment(&ctx->next);
		if (t >= ctx->ntasks) {
			break;
		}
		obj_chunk_t *ch = &ctx->chunks[t];
		if (ch->v_buf.len) {
			memcpy(pos_temp.data + ctx->v_off[t], ch->v_buf.data, (size_t)ch->v_buf.len * sizeof(float));
		}
		if (ctx->udim) {
			if (ch->vt_buf.len) {
				memcpy(uv_temp.data + ctx->vt_off[t], ch->vt_buf.data, (size_t)ch->vt_buf.len * sizeof(float));
			}
		}
		else if (ch->vt_q_buf.len) {
			memcpy(uv_q_temp.data + ctx->vt_off[t], ch->vt_q_buf.data, (size_t)ch->vt_q_buf.len * sizeof(obj_i16x2_t));
		}
		if (ch->vn_buf.len) {
			memcpy(nor_temp.data + ctx->vn_off[t], ch->vn_buf.data, (size_t)ch->vn_buf.len * sizeof(obj_i16x3_t));
		}
		OBJ_FREE(ch->v_buf);
		OBJ_FREE(ch->vt_buf);
		OBJ_FREE(ch->vt_q_buf);
		OBJ_FREE(ch->vn_buf);
	}
}

static void obj_fixup_worker(void *vctx, int tid, int nthreads) {
	(void)tid;
	(void)nthreads;
	obj_part_ctx_t *ctx     = vctx;
	const float    *pos_buf = pos_temp.data;
	for (;;) {
		int t = iron_atomic_increment(&ctx->next);
		if (t >= ctx->ntasks) {
			break;
		}
		obj_chunk_t *ch = &ctx->chunks[t];

		for (uint32_t q = 0; q < ch->quads.len; ++q) {
			uint32_t off = (uint32_t)ch->quads.data[q];
			int32_t *po  = ch->f_pos.data + off;
			if (!quad_diagonal_valid(pos_buf, po[0], po[1], po[2], po[5])) {
				int32_t v0 = po[0], v1 = po[1], v2 = po[2], v3 = po[5];
				po[0] = v1;
				po[1] = v2;
				po[2] = v3;
				po[3] = v1;
				po[4] = v3;
				po[5] = v0;
				if (ctx->has_uv && off + 6 <= ch->f_uv.len) {
					int32_t *uo = ch->f_uv.data + off, u0 = uo[0], u1 = uo[1], u2 = uo[2], u3 = uo[5];
					uo[0] = u1;
					uo[1] = u2;
					uo[2] = u3;
					uo[3] = u1;
					uo[4] = u3;
					uo[5] = u0;
				}
				if (ctx->has_nor && off + 6 <= ch->f_nor.len) {
					int32_t *no = ch->f_nor.data + off, n0 = no[0], n1 = no[1], n2 = no[2], n3 = no[5];
					no[0] = n1;
					no[1] = n2;
					no[2] = n3;
					no[3] = n1;
					no[4] = n3;
					no[5] = n0;
				}
			}
		}

		uint32_t p_shr = 0, u_shr = 0, n_shr = 0;
		for (uint32_t g = 0; g < ch->ngons.len; ++g) {
			obj_ngon_t     ng = ch->ngons.data[g];
			const uint8_t *lp = ctx->bytes + ng.line_off, *lend = ctx->bytes + ctx->starts[t + 1];
			int32_t        va[512], ua[512], na[512];
			int            ui = 0, ni = 0, vi = parse_face_tokens(&lp, lend, va, ua, na, &ui, &ni);
			bool           ng_uv = ui == vi, ng_nor = ni == vi;
			float          nx, ny, nz;
			if (nor_temp.len > 0 && ng_nor) {
				obj_i16x3_t nr = nor_temp.data[na[0]];
				nx             = (float)nr.x;
				ny             = (float)nr.y;
				nz             = (float)nr.z;
			}
			else {
				const float *p0 = pos_buf + (size_t)va[0] * 3, *p1 = pos_buf + (size_t)va[1] * 3, *p2 = pos_buf + (size_t)va[2] * 3;
				calc_normal_f3(p0[0], p0[1], p0[2], p1[0], p1[1], p1[2], p2[0], p2[1], p2[2], &nx, &ny, &nz);
			}
			float nxa = fabsf(nx), nya = fabsf(ny), nza = fabsf(nz);
			bool  flip  = nx + ny + nz > 0.0f;
			int   axis  = nxa > nya && nxa > nza ? 0 : nya > nxa && nya > nza ? 1 : 2;
			int   axis0 = axis == 0 ? (flip ? 2 : 1) : axis == 1 ? (flip ? 0 : 2) : (flip ? 1 : 0);
			int   axis1 = axis == 0 ? (flip ? 1 : 2) : axis == 1 ? (flip ? 2 : 0) : (flip ? 0 : 1);

			uint32_t op = ng.out_pos - p_shr, ou = ng.out_uv - u_shr, on = ng.out_nor - n_shr, em = 0;
			int      loops = 0, i = -1;
			while (vi > 3 && loops++ < vi) {
				i        = (i + 1) % vi;
				int   i1 = (i + 1) % vi, i2 = (i + 2) % vi;
				float v0x = pos_buf[va[i] * 3 + axis0], v0y = pos_buf[va[i] * 3 + axis1];
				float v1x = pos_buf[va[i1] * 3 + axis0], v1y = pos_buf[va[i1] * 3 + axis1];
				float v2x = pos_buf[va[i2] * 3 + axis0], v2y = pos_buf[va[i2] * 3 + axis1];
				if ((v0x - v1x) * (v2y - v1y) - (v0y - v1y) * (v2x - v1x) <= 0.0f) {
					continue;
				}
				bool overlap = false;
				for (int j = 0; j < vi - 3; ++j) {
					int j0 = va[(i + 3 + j) % vi] * 3;
					if (pnpoly(v0x, v0y, v1x, v1y, v2x, v2y, pos_buf[j0 + axis0], pos_buf[j0 + axis1])) {
						overlap = true;
						break;
					}
				}
				if (overlap) {
					continue;
				}
				ch->f_pos.data[op + em]     = va[i];
				ch->f_pos.data[op + em + 1] = va[i1];
				ch->f_pos.data[op + em + 2] = va[i2];
				if (ng_uv) {
					ch->f_uv.data[ou + em]     = ua[i];
					ch->f_uv.data[ou + em + 1] = ua[i1];
					ch->f_uv.data[ou + em + 2] = ua[i2];
				}
				if (ng_nor) {
					ch->f_nor.data[on + em]     = na[i];
					ch->f_nor.data[on + em + 1] = na[i1];
					ch->f_nor.data[on + em + 2] = na[i2];
				}
				em += 3;
				for (int j = (i + 1) % vi; j < vi - 1; ++j) {
					va[j] = va[j + 1];
					ua[j] = ua[j + 1];
					na[j] = na[j + 1];
				}
				vi--;
				i--;
				loops = 0;
			}
			ch->f_pos.data[op + em]     = va[0];
			ch->f_pos.data[op + em + 1] = va[1];
			ch->f_pos.data[op + em + 2] = va[2];
			if (ng_uv) {
				ch->f_uv.data[ou + em]     = ua[0];
				ch->f_uv.data[ou + em + 1] = ua[1];
				ch->f_uv.data[ou + em + 2] = ua[2];
			}
			if (ng_nor) {
				ch->f_nor.data[on + em]     = na[0];
				ch->f_nor.data[on + em + 1] = na[1];
				ch->f_nor.data[on + em + 2] = na[2];
			}
			em += 3;
			if (em < ng.reserved) {
				uint32_t u = ng.reserved - em;
				memmove(ch->f_pos.data + op + em, ch->f_pos.data + op + ng.reserved, (size_t)(ch->f_pos.len - (op + ng.reserved)) * 4);
				ch->f_pos.len -= u;
				p_shr += u;
				if (ng_uv) {
					memmove(ch->f_uv.data + ou + em, ch->f_uv.data + ou + ng.reserved, (size_t)(ch->f_uv.len - (ou + ng.reserved)) * 4);
					ch->f_uv.len -= u;
					u_shr += u;
				}
				if (ng_nor) {
					memmove(ch->f_nor.data + on + em, ch->f_nor.data + on + ng.reserved, (size_t)(ch->f_nor.len - (on + ng.reserved)) * 4);
					ch->f_nor.len -= u;
					n_shr += u;
				}
			}
		}
		OBJ_FREE(ch->quads);
		OBJ_FREE(ch->ngons);
	}
}

static void obj_scale_worker(void *vctx, int tid, int nthreads) {
	(void)nthreads;
	obj_part_ctx_t *ctx     = vctx;
	int             nslices = ctx->total_corners >= OBJ_MIN_PAR_CORNERS ? OBJ_MAX_TASKS : 1;
	const float    *pos_buf = pos_temp.data;
	float           mx      = 0.0f;
	uint32_t        lo = UINT32_MAX, hi = 0;
	for (;;) {
		int s = iron_atomic_increment(&ctx->next);
		if (s >= nslices) {
			break;
		}
		uint32_t begin = (uint32_t)((uint64_t)ctx->total_corners * s / nslices);
		uint32_t end   = (uint32_t)((uint64_t)ctx->total_corners * (s + 1) / nslices);
		uint32_t g     = begin;
		int      c     = 0;
		while (c < ctx->ntasks && ctx->corner_base[c + 1] <= g) {
			c++;
		}
		while (g < end && c < ctx->ntasks) {
			uint32_t       stop = end < ctx->corner_base[c + 1] ? end : ctx->corner_base[c + 1];
			const int32_t *fp   = ctx->chunks[c].f_pos.data + (g - ctx->corner_base[c]);
			for (uint32_t i = 0, cnt = stop - g; i < cnt; ++i) {
				uint32_t pi = (uint32_t)fp[i];
				if (pi < lo)
					lo = pi;
				if (pi > hi)
					hi = pi;
				const float *p  = pos_buf + (size_t)pi * 3;
				float        f0 = fabsf(p[0]), f1 = fabsf(p[1]), f2 = fabsf(p[2]);
				if (f0 > mx)
					mx = f0;
				if (f1 > mx)
					mx = f1;
				if (f2 > mx)
					mx = f2;
			}
			g = stop;
			c++;
		}
	}
	ctx->scale_pos[tid] = mx;
	ctx->min_pi[tid]    = lo;
	ctx->max_pi[tid]    = hi;
}

// ---- Phase 3: Unified L2-resident bucketed pack & weld (1 or N threads) ----

static inline uint64_t obj_vert_hash(uint64_t p, uint32_t q, uint32_t t) {
	uint64_t h = p * 0x9E3779B97F4A7C15ull ^ (((uint64_t)q << 32) | t) * 0xC2B2AE3D27D4EB4Full;
	h ^= h >> 30;
	h *= 0xBF58476D1CE4E5B9ull;
	return h ^ (h >> 27);
}

typedef struct {
	obj_chunk_t     *chunks;
	uint32_t         corner_base[OBJ_MAX_TASKS + 1];
	uint32_t         slice_bounds[OBJ_MAX_TASKS + 1];
	int              nchunks, nslices, nbuckets;
	uint32_t         bucket_mask;
	float            inv;
	bool             y_to_z, has_nor, has_uv;
	const int32_t   *uv_flat;
	obj_i16x3_t     *pos_q;
	uint32_t         min_pi, pos_q_len;
	uint8_t         *bucket_of;
	int16_t         *posa, *nora, *texa;
	uint32_t        *inda;
	obj_arena_t      arenas[OBJ_MAX_THREADS];
	obj_slab_t      *bhead[OBJ_MAX_TASKS][OBJ_MAX_BUCKETS];
	obj_slab_t      *btail[OBJ_MAX_TASKS][OBJ_MAX_BUCKETS];
	uint32_t         bcount[OBJ_MAX_TASKS][OBJ_MAX_BUCKETS];
	uint32_t         slice_id_off[OBJ_MAX_TASKS][OBJ_MAX_BUCKETS];
	obj_pvert_t     *buniq[OBJ_MAX_BUCKETS];
	uint32_t        *b_ids[OBJ_MAX_BUCKETS];
	uint32_t         bucket_ucnt[OBJ_MAX_BUCKETS];
	uint32_t         bucket_base[OBJ_MAX_BUCKETS];
	volatile int32_t next;
} obj_weld_ctx_t;

static inline void obj_bucket_push(obj_weld_ctx_t *ctx, int slice, int tid, uint32_t gidx, uint64_t p, uint32_t q, uint32_t t) {
	uint32_t b           = (uint32_t)(obj_vert_hash(p, q, t) >> 56) & ctx->bucket_mask;
	ctx->bucket_of[gidx] = (uint8_t)b;
	obj_slab_t *tail     = ctx->btail[slice][b];
	if (tail == NULL || tail->count == OBJ_SLAB_ITEMS) {
		obj_slab_t *s = obj_arena_slab(&ctx->arenas[tid]);
		if (tail) {
			tail->next = s;
		}
		else {
			ctx->bhead[slice][b] = s;
		}
		ctx->btail[slice][b] = tail = s;
	}
	tail->items[tail->count++] = (obj_pvert_t){p, q, t};
	ctx->bcount[slice][b]++;
}

static inline obj_i16x3_t obj_quant_pos(const float *pf, float inv, bool yz) {
	return (obj_i16x3_t){(int16_t)(int)(pf[0] * inv), (int16_t)(int)((yz ? -pf[2] : pf[1]) * inv), (int16_t)(int)((yz ? pf[1] : pf[2]) * inv)};
}

static void obj_qpos_worker(void *vctx, int tid, int nthreads) {
	(void)tid;
	(void)nthreads;
	obj_weld_ctx_t *ctx = vctx;
	const float    *pb  = pos_temp.data;
	float           inv = ctx->inv;
	bool            yz  = ctx->y_to_z;
	uint32_t        cnt = ctx->pos_q_len;
	int             ns  = cnt >= OBJ_MIN_PAR_CORNERS ? OBJ_MAX_TASKS : 1;
	for (;;) {
		int s = iron_atomic_increment(&ctx->next);
		if (s >= ns) {
			break;
		}
		uint32_t a = (uint32_t)((uint64_t)cnt * s / ns);
		uint32_t b = (uint32_t)((uint64_t)cnt * (s + 1) / ns);
		for (uint32_t i = a; i < b; ++i) {
			ctx->pos_q[i] = obj_quant_pos(pb + (size_t)(ctx->min_pi + i) * 3, inv, yz);
		}
	}
}

static void obj_pack_worker(void *vctx, int tid, int nthreads) {
	(void)nthreads;
	obj_weld_ctx_t    *ctx     = vctx;
	const float       *pos_buf = pos_temp.data;
	const obj_i16x3_t *pos_q   = ctx->pos_q;
	const obj_i16x3_t *nor_buf = nor_temp.data;
	const obj_i16x2_t *uvq_buf = uv_q_temp.data;
	uint32_t           min_pi  = ctx->min_pi;
	float              inv     = ctx->inv;
	bool               yz      = ctx->y_to_z;
	for (;;) {
		int sl = iron_atomic_increment(&ctx->next);
		if (sl >= ctx->nslices) {
			break;
		}
		uint32_t g   = ctx->slice_bounds[sl];
		uint32_t end = ctx->slice_bounds[sl + 1];
		int      c   = 0;
		while (c < ctx->nchunks && ctx->corner_base[c + 1] <= g) {
			c++;
		}
		while (g < end && c < ctx->nchunks) {
			uint32_t       stop = end < ctx->corner_base[c + 1] ? end : ctx->corner_base[c + 1];
			uint32_t       loc  = g - ctx->corner_base[c];
			uint32_t       cnt  = stop - g;
			const int32_t *fp   = ctx->chunks[c].f_pos.data + loc;
			const int32_t *fn   = ctx->has_nor ? ctx->chunks[c].f_nor.data + loc : NULL;
			const int32_t *fu   = ctx->has_uv ? (ctx->uv_flat ? ctx->uv_flat + g : ctx->chunks[c].f_uv.data + loc) : NULL;
			if (ctx->has_nor) {
				for (uint32_t i = 0; i < cnt; ++i) {
					obj_i16x3_t pq    = pos_q ? pos_q[(uint32_t)fp[i] - min_pi] : obj_quant_pos(pos_buf + (size_t)fp[i] * 3, inv, yz);
					obj_i16x3_t nr    = nor_buf[fn[i]];
					int16_t     pv[4] = {pq.x, pq.y, pq.z, yz ? nr.y : nr.z};
					int16_t     nv[2] = {nr.x, yz ? (int16_t)-nr.z : nr.y};
					uint64_t    p;
					uint32_t    q, t = 0;
					memcpy(&p, pv, 8);
					memcpy(&q, nv, 4);
					if (fu) {
						memcpy(&t, &uvq_buf[fu[i]], 4);
					}
					obj_bucket_push(ctx, sl, tid, g + i, p, q, t);
				}
			}
			else {
				for (uint32_t i = 0; i + 2 < cnt; i += 3) {
					int16_t pv[3][4];
					for (uint32_t k = 0; k < 3; ++k) {
						obj_i16x3_t pq = pos_q ? pos_q[(uint32_t)fp[i + k] - min_pi] : obj_quant_pos(pos_buf + (size_t)fp[i + k] * 3, inv, yz);
						pv[k][0]       = pq.x;
						pv[k][1]       = pq.y;
						pv[k][2]       = pq.z;
					}
					float nx, ny, nz;
					calc_normal_f3(pv[0][0], pv[0][1], pv[0][2], pv[1][0], pv[1][1], pv[1][2], pv[2][0], pv[2][1], pv[2][2], &nx, &ny, &nz);
					int16_t  nv[2] = {(int16_t)(int)(nx * 32767), (int16_t)(int)(ny * 32767)};
					int16_t  nz16  = (int16_t)(int)(nz * 32767);
					uint32_t q;
					memcpy(&q, nv, 4);
					for (uint32_t k = 0; k < 3; ++k) {
						pv[k][3] = nz16;
						uint64_t p;
						uint32_t t = 0;
						memcpy(&p, pv[k], 8);
						if (fu) {
							memcpy(&t, &uvq_buf[fu[i + k]], 4);
						}
						obj_bucket_push(ctx, sl, tid, g + i + k, p, q, t);
					}
				}
			}
			g = stop;
			c++;
		}
	}
}

static void obj_dedup_worker(void *vctx, int tid, int nthreads) {
	(void)tid;
	(void)nthreads;
	obj_weld_ctx_t *ctx   = vctx;
	uint32_t       *table = NULL, tcap = 0;
	for (;;) {
		int b = iron_atomic_increment(&ctx->next);
		if (b >= ctx->nbuckets) {
			break;
		}
		uint32_t m = 0;
		for (int s = 0; s < ctx->nslices; ++s) {
			ctx->slice_id_off[s][b] = m;
			m += ctx->bcount[s][b];
		}
		if (m == 0) {
			ctx->bucket_ucnt[b] = 0;
			continue;
		}
		uint32_t cap = 64;
		while (cap < m * 2) {
			cap <<= 1;
		}
		if (cap > tcap) {
			free(table);
			table = malloc((size_t)cap * 4);
			tcap  = cap;
		}
		memset(table, 0, (size_t)cap * 4);
		obj_pvert_t *uniq = malloc((size_t)m * sizeof(obj_pvert_t));
		uint32_t    *ids  = malloc((size_t)m * 4);
		uint32_t     mask = cap - 1, ucnt = 0, out = 0;
		for (int sl = 0; sl < ctx->nslices; ++sl) {
			for (obj_slab_t *s = ctx->bhead[sl][b]; s; s = s->next) {
				for (uint32_t i = 0; i < s->count; ++i) {
					obj_pvert_t v   = s->items[i];
					uint64_t    h   = obj_vert_hash(v.p, v.q, v.t);
					uint32_t    tag = (((uint32_t)(h >> 24)) & 0xFFu) | 1u;
					uint32_t    idx = (uint32_t)h & mask;
					for (;;) {
						uint32_t entry = table[idx];
						if (entry == 0) {
							table[idx] = (tag << 24) | ucnt;
							uniq[ucnt] = v;
							ids[out++] = ucnt++;
							break;
						}
						if ((entry >> 24) == tag) {
							uint32_t e = entry & 0x00FFFFFFu;
							if (uniq[e].p == v.p && uniq[e].q == v.q && uniq[e].t == v.t) {
								ids[out++] = e;
								break;
							}
						}
						idx = (idx + 1) & mask;
					}
				}
			}
		}
		if (ucnt < m / 2) {
			uniq = realloc(uniq, (size_t)ucnt * sizeof(obj_pvert_t));
		}
		ctx->buniq[b]       = uniq;
		ctx->b_ids[b]       = ids;
		ctx->bucket_ucnt[b] = ucnt;
	}
	free(table);
}

static void obj_copy_verts_worker(void *vctx, int tid, int nthreads) {
	(void)tid;
	(void)nthreads;
	obj_weld_ctx_t *ctx = vctx;
	for (;;) {
		int b = iron_atomic_increment(&ctx->next);
		if (b >= ctx->nbuckets) {
			break;
		}
		uint32_t ucnt = ctx->bucket_ucnt[b];
		if (ucnt == 0) {
			continue;
		}
		uint32_t     base = ctx->bucket_base[b];
		obj_pvert_t *u    = ctx->buniq[b];
		int16_t     *pa = ctx->posa + (size_t)base * 4, *na = ctx->nora + (size_t)base * 2;
		int16_t     *ta = ctx->texa ? ctx->texa + (size_t)base * 2 : NULL;
		for (uint32_t i = 0; i < ucnt; ++i) {
			memcpy(pa + (size_t)i * 4, &u[i].p, 8);
			memcpy(na + (size_t)i * 2, &u[i].q, 4);
			if (ta) {
				memcpy(ta + (size_t)i * 2, &u[i].t, 4);
			}
		}
		free(u);
		ctx->buniq[b] = NULL;
	}
}

static void obj_write_inda_worker(void *vctx, int tid, int nthreads) {
	(void)tid;
	(void)nthreads;
	obj_weld_ctx_t *ctx = vctx;
	for (;;) {
		int sl = iron_atomic_increment(&ctx->next);
		if (sl >= ctx->nslices) {
			break;
		}
		const uint32_t *cur[OBJ_MAX_BUCKETS];
		for (int b = 0; b < ctx->nbuckets; ++b) {
			cur[b] = ctx->b_ids[b] ? ctx->b_ids[b] + ctx->slice_id_off[sl][b] : NULL;
		}
		for (uint32_t g = ctx->slice_bounds[sl], end = ctx->slice_bounds[sl + 1]; g < end; ++g) {
			uint32_t b   = ctx->bucket_of[g];
			ctx->inda[g] = ctx->bucket_base[b] + *cur[b]++;
		}
	}
}

// ---- UDIM tile splitting helper ----

static inline int obj_get_tile(const float *uv, int32_t i1, int32_t i2, int32_t i3, int tu) {
	int u = (int)((uv[(size_t)i1 * 2] + uv[(size_t)i2 * 2] + uv[(size_t)i3 * 2]) / 3);
	int v = (int)((uv[(size_t)i1 * 2 + 1] + uv[(size_t)i2 * 2 + 1] + uv[(size_t)i3 * 2 + 1]) / 3);
	return u + v * tu;
}

static void obj_process_udim(raw_mesh_t *part, const int32_t *uv_flat, uint32_t total_corners) {
	int tu = 1, tv = 1;
	for (uint32_t i = 0; i < uv_temp.len / 2; ++i) {
		while (uv_temp.data[i * 2] > tu)
			tu++;
		while (uv_temp.data[i * 2 + 1] > tv)
			tv++;
	}
	uint32_t  ntris = total_corners / 3;
	int      *ttile = malloc((size_t)ntris * sizeof(int));
	uint32_t *num   = calloc((size_t)tu * tv, sizeof(uint32_t));
	for (uint32_t i = 0; i < ntris; ++i) {
		int tile = obj_get_tile(uv_temp.data, uv_flat[i * 3], uv_flat[i * 3 + 1], uv_flat[i * 3 + 2], tu);
		ttile[i] = tile;
		num[tile] += 3;
	}
	part->udims   = any_array_create((uint32_t)(tu * tv));
	part->udims_u = tu;
	part->udims_v = tv;
	for (int i = 0; i < tu * tv; ++i) {
		part->udims->buffer[i] = u32_array_create(num[i]);
		num[i]                 = 0;
	}
	int16_t *uvt = calloc(uv_temp.len, sizeof(int16_t));
	for (uint32_t i = 0; i < ntris; ++i) {
		uint32_t     i1 = i * 3, i2 = i1 + 1, i3 = i1 + 2;
		int          tile = ttile[i], tile_u = tile % tu, tile_v = tile / tu;
		u32_array_t *a               = part->udims->buffer[tile];
		uint32_t     w               = num[tile];
		a->buffer[w]                 = i1;
		a->buffer[w + 1]             = i2;
		a->buffer[w + 2]             = i3;
		num[tile]                    = w + 3;
		uvt[(size_t)uv_flat[i1] * 2] = uvt[(size_t)uv_flat[i2] * 2] = uvt[(size_t)uv_flat[i3] * 2] = (int16_t)tile_u;
		uvt[(size_t)uv_flat[i1] * 2 + 1] = uvt[(size_t)uv_flat[i2] * 2 + 1] = uvt[(size_t)uv_flat[i3] * 2 + 1] = (int16_t)tile_v;
	}
	for (uint32_t i = 0; i < uv_temp.len; ++i) {
		uv_temp.data[i] -= uvt[i];
	}
	free(uvt);
	free(ttile);
	free(num);
	uint32_t nuv = uv_temp.len / 2;
	if (uv_q_temp.cap < nuv) {
		obj_grow((void **)&uv_q_temp.data, &uv_q_temp.cap, nuv, sizeof(obj_i16x2_t));
	}
	uv_q_temp.len = nuv;
	for (uint32_t i = 0; i < nuv; ++i) {
		uv_q_temp.data[i] = quantize_uv(uv_temp.data[i * 2], uv_temp.data[i * 2 + 1]);
	}
}

// 'o' for object split, 'g' for groups, 'u'semtl for materials
raw_mesh_t *obj_parse(buffer_t *file_bytes, char split_code, uint64_t start_pos, bool udim) {
	const uint8_t *bytes = file_bytes->buffer;
	size_t         blen  = file_bytes->length;

	raw_mesh_t *part = calloc(1, sizeof(raw_mesh_t));
	part->scale_pos = part->scale_tex = 1.0f;
	part->udims_u = part->udims_v = 1;
	part->name                    = string_copy(str);
	if (start_pos == 0) {
		free_temp_buffers();
	}

	int hw = iron_hardware_threads();
	if (hw > 4) {
		hw -= 2;
	}
	if (hw > OBJ_MAX_THREADS) {
		hw = OBJ_MAX_THREADS;
	}
	if (hw < 1) {
		hw = 1;
	}

	obj_pool_t pool = {.size = 1};
	obj_warg_t pargs[OBJ_MAX_THREADS];
	bool       pool_live = false;

	if (!udim && start_pos == 0) {
		if (blen >= OBJ_MIN_PAR_BYTES && hw > 1) {
			obj_pool_start(&pool, pargs, hw);
			pool_live = true;
		}
		obj_build_part_index(&pool, bytes, blen, split_code);
	}

	uint64_t part_end = blen;
	bool     has_next = false;
	if (!udim && cached_parts && cached_bytes == bytes && cached_len == blen && cached_split == split_code && cached_idx < cached_count &&
	    cached_parts[cached_idx].start == start_pos) {
		part_end = cached_parts[cached_idx].end;
		has_next = cached_parts[cached_idx].has_next;
		cached_idx++;
	}
	else if (!udim) {
		// Fallback for non-sequential start_pos calls
		const uint8_t *p = bytes + start_pos, *end = bytes + blen;
		bool           ro = false, rf = false;
		while (p < end) {
			uint8_t c0 = *p;
			if (ro && rf && (c0 == 'v' || c0 == (uint8_t)split_code)) {
				part_end = (uint64_t)(p - bytes);
				has_next = true;
				break;
			}
			if (c0 == 'f') {
				rf = true;
			}
			else if (c0 == (uint8_t)split_code) {
				ro = true;
			}
			p = next_line_ptr(p, end);
		}
	}
	part->pos      = part_end;
	part->has_next = has_next;

	uint64_t psize   = part_end - start_pos;
	int      nchunks = 1;
	if (psize >= OBJ_MIN_PAR_BYTES && hw > 1) {
		if (!pool_live) {
			obj_pool_start(&pool, pargs, hw);
			pool_live = true;
		}
		nchunks = hw * 2;
		if (nchunks > OBJ_MAX_TASKS) {
			nchunks = OBJ_MAX_TASKS;
		}
		if ((uint64_t)nchunks > psize / 32768) {
			nchunks = (int)(psize / 32768);
		}
		if (nchunks < 1) {
			nchunks = 1;
		}
	}
	else if (pool_live) {
		obj_pool_stop(&pool);
		pool_live = false;
	}

	// Phase 1: Parse [start_pos, part_end)
	obj_chunk_t    chunks[OBJ_MAX_TASKS];
	obj_part_ctx_t pctx;
	memset(chunks, 0, (size_t)nchunks * sizeof(obj_chunk_t));
	memset(&pctx, 0, sizeof(pctx));
	pctx.bytes      = bytes;
	pctx.chunks     = chunks;
	pctx.ntasks     = nchunks;
	pctx.split_code = split_code;
	pctx.udim       = udim;
	pctx.starts[0]  = start_pos;
	for (int t = 1; t < nchunks; ++t) {
		uint64_t       off = start_pos + (psize * (uint64_t)t / (uint64_t)nchunks);
		const uint8_t *nl  = off < part_end ? memchr(bytes + off, '\n', (size_t)(part_end - off)) : NULL;
		off                = nl ? (uint64_t)(nl - bytes) + 1 : part_end;
		pctx.starts[t]     = off < pctx.starts[t - 1] ? pctx.starts[t - 1] : off;
	}
	pctx.starts[nchunks] = part_end;
	obj_pool_run(&pool, obj_parse_worker, &pctx);

	for (int t = nchunks - 1; t >= 0; --t) {
		if (chunks[t].has_name) {
			strcpy(str, chunks[t].name);
			free(part->name);
			part->name = string_copy(str);
			break;
		}
	}

	// Phase 2a: Merge v / vt / vn and free per-chunk attribute buffers
	uint32_t vt_tot = udim ? uv_temp.len : uv_q_temp.len, v_tot = pos_temp.len, vn_tot = nor_temp.len;
	uint32_t tf_uv = 0, tf_nor = 0;
	bool     saw_zero_uv = false, has_fixups = false;
	for (int t = 0; t < nchunks; ++t) {
		pctx.v_off[t] = v_tot;
		v_tot += chunks[t].v_buf.len;
		pctx.vt_off[t] = vt_tot;
		vt_tot += udim ? chunks[t].vt_buf.len : chunks[t].vt_q_buf.len;
		pctx.vn_off[t] = vn_tot;
		vn_tot += chunks[t].vn_buf.len;
		tf_uv += chunks[t].f_uv.len;
		tf_nor += chunks[t].f_nor.len;
		if (chunks[t].saw_zero_uv) {
			saw_zero_uv = true;
		}
		if (chunks[t].quads.len || chunks[t].ngons.len) {
			has_fixups = true;
		}
	}
	if (v_tot > pos_temp.cap) {
		obj_grow((void **)&pos_temp.data, &pos_temp.cap, v_tot, sizeof(float));
	}
	pos_temp.len = v_tot;
	if (udim) {
		if (vt_tot > uv_temp.cap) {
			obj_grow((void **)&uv_temp.data, &uv_temp.cap, vt_tot, sizeof(float));
		}
		uv_temp.len = vt_tot;
	}
	else {
		if (vt_tot > uv_q_temp.cap) {
			obj_grow((void **)&uv_q_temp.data, &uv_q_temp.cap, vt_tot, sizeof(obj_i16x2_t));
		}
		uv_q_temp.len = vt_tot;
	}
	if (vn_tot > nor_temp.cap) {
		obj_grow((void **)&nor_temp.data, &nor_temp.cap, vn_tot, sizeof(obj_i16x3_t));
	}
	nor_temp.len = vn_tot;

	pctx.next = 0;
	obj_pool_run(&pool, obj_merge_attr_worker, &pctx);

	bool has_uv  = (udim ? uv_temp.len > 0 : uv_q_temp.len > 0) && tf_uv > 0;
	bool has_nor = nor_temp.len > 0 && tf_nor > 0;
	if (has_uv && saw_zero_uv) {
		console_info("Warning: Mesh is not fully UV unwrapped");
	}

	// Phase 2b: Quad/ngon fixups
	if (has_fixups) {
		pctx.has_uv  = has_uv;
		pctx.has_nor = has_nor;
		pctx.next    = 0;
		obj_pool_run(&pool, obj_fixup_worker, &pctx);
	}

	uint32_t total_corners = 0;
	tf_uv                  = 0;
	for (int t = 0; t < nchunks; ++t) {
		pctx.corner_base[t] = total_corners;
		total_corners += chunks[t].f_pos.len;
		tf_uv += chunks[t].f_uv.len;
	}
	pctx.corner_base[nchunks] = total_corners;
	pctx.total_corners        = total_corners;

	// Phase 2c: scale_pos reduction
	pctx.next = 0;
	obj_pool_run(&pool, obj_scale_worker, &pctx);
	float    scale_pos = 0.0f;
	uint32_t min_pi = UINT32_MAX, max_pi = 0;
	for (int t = 0; t < pool.size; ++t) {
		if (pctx.scale_pos[t] > scale_pos)
			scale_pos = pctx.scale_pos[t];
		if (pctx.min_pi[t] < min_pi)
			min_pi = pctx.min_pi[t];
		if (pctx.max_pi[t] > max_pi)
			max_pi = pctx.max_pi[t];
	}
	part->scale_pos = scale_pos;
	float inv       = 32767 * (1 / part->scale_pos);

	int32_t *uv_flat = NULL;
	if (has_uv && (tf_uv < total_corners || udim)) {
		uint32_t missing = tf_uv < total_corners ? (total_corners - tf_uv) : 0;
		uv_flat          = malloc((size_t)total_corners * 4);
		if (missing) {
			memset(uv_flat, 0, (size_t)missing * 4);
			console_info("Warning: Mesh is not fully UV unwrapped");
		}
		for (uint32_t t = 0, dst = missing; t < (uint32_t)nchunks; ++t) {
			if (chunks[t].f_uv.len) {
				memcpy(uv_flat + dst, chunks[t].f_uv.data, (size_t)chunks[t].f_uv.len * 4);
				dst += chunks[t].f_uv.len;
			}
		}
		if (udim) {
			obj_process_udim(part, uv_flat, total_corners);
		}
	}

	// Phase 3: Unified bucketed pack & weld (1 bucket / 1 slice for small parts, 64-128 buckets for large parts)
	if (total_corners == 0) {
		part->posa = calloc(1, sizeof(i16_array_t));
		part->nora = calloc(1, sizeof(i16_array_t));
		part->inda = calloc(1, sizeof(u32_array_t));
		free(uv_flat);
	}
	else {
		bool par = total_corners >= OBJ_MIN_PAR_CORNERS && hw > 1;
		if (par && !pool_live) {
			obj_pool_start(&pool, pargs, hw);
			pool_live = true;
		}
		int pbits    = par ? (total_corners >= 2097152 ? 7 : 6) : 0;
		int nbuckets = 1 << pbits;
		int nslices  = par ? (pool.size * 2 > OBJ_MAX_TASKS ? OBJ_MAX_TASKS : pool.size * 2) : 1;

		obj_weld_ctx_t *wctx = calloc(1, sizeof(obj_weld_ctx_t));
		wctx->chunks         = chunks;
		memcpy(wctx->corner_base, pctx.corner_base, (size_t)(nchunks + 1) * sizeof(uint32_t));
		for (int s = 0; s < nslices; ++s) {
			wctx->slice_bounds[s] = (uint32_t)((uint64_t)(total_corners / 3) * s / nslices) * 3;
		}
		wctx->slice_bounds[nslices] = total_corners;
		wctx->nchunks               = nchunks;
		wctx->nslices               = nslices;
		wctx->nbuckets              = nbuckets;
		wctx->bucket_mask           = (uint32_t)(nbuckets - 1);
		wctx->inv                   = inv;
		wctx->y_to_z                = obj_parse_y_to_z_up;
		wctx->has_nor               = has_nor;
		wctx->has_uv                = has_uv;
		wctx->uv_flat               = uv_flat;
		wctx->bucket_of             = malloc((size_t)total_corners);

		if (max_pi >= min_pi && max_pi < pos_temp.len / 3) {
			uint64_t span = (uint64_t)max_pi - (uint64_t)min_pi + 1;
			if (span <= (uint64_t)total_corners * 2) {
				wctx->min_pi    = min_pi;
				wctx->pos_q_len = (uint32_t)span;
				wctx->pos_q     = malloc((size_t)span * sizeof(obj_i16x3_t));
				wctx->next      = 0;
				obj_pool_run(&pool, obj_qpos_worker, wctx);
			}
		}

		wctx->next = 0;
		obj_pool_run(&pool, obj_pack_worker, wctx);
		free(wctx->pos_q);
		wctx->pos_q = NULL;
		for (int t = 0; t < nchunks; ++t) {
			OBJ_FREE(chunks[t].f_pos);
			OBJ_FREE(chunks[t].f_uv);
			OBJ_FREE(chunks[t].f_nor);
		}
		free(uv_flat);

		wctx->next = 0;
		obj_pool_run(&pool, obj_dedup_worker, wctx);
		for (int t = 0; t < pool.size; ++t) {
			obj_arena_free(&wctx->arenas[t]);
		}

		uint32_t vcount = 0;
		for (int b = 0; b < nbuckets; ++b) {
			wctx->bucket_base[b] = vcount;
			vcount += wctx->bucket_ucnt[b];
		}
		part->vertex_count = (int)vcount;
		part->index_count  = (int)total_corners;

		part->posa         = calloc(1, sizeof(i16_array_t));
		part->posa->length = part->posa->capacity = (size_t)vcount * 4;
		part->posa->buffer                        = malloc((size_t)vcount * 4 * sizeof(int16_t));
		part->nora                                = calloc(1, sizeof(i16_array_t));
		part->nora->length = part->nora->capacity = (size_t)vcount * 2;
		part->nora->buffer                        = malloc((size_t)vcount * 2 * sizeof(int16_t));
		if (has_uv) {
			part->texa         = calloc(1, sizeof(i16_array_t));
			part->texa->length = part->texa->capacity = (size_t)vcount * 2;
			part->texa->buffer                        = malloc((size_t)vcount * 2 * sizeof(int16_t));
		}
		wctx->posa = part->posa->buffer;
		wctx->nora = part->nora->buffer;
		wctx->texa = part->texa ? part->texa->buffer : NULL;
		wctx->next = 0;
		obj_pool_run(&pool, obj_copy_verts_worker, wctx);

		part->inda         = calloc(1, sizeof(u32_array_t));
		part->inda->length = part->inda->capacity = total_corners;
		part->inda->buffer                        = malloc((size_t)total_corners * sizeof(uint32_t));
		wctx->inda                                = part->inda->buffer;
		wctx->next                                = 0;
		obj_pool_run(&pool, obj_write_inda_worker, wctx);

		for (int b = 0; b < nbuckets; ++b) {
			free(wctx->b_ids[b]);
		}
		free(wctx->bucket_of);
		free(wctx);

		if (part->udims) {
			for (uint32_t i = 0; i < part->udims->length; ++i) {
				u32_array_t *a = part->udims->buffer[i];
				for (uint32_t j = 0; j < a->length; ++j) {
					a->buffer[j] = part->inda->buffer[a->buffer[j]];
				}
			}
		}
	}

	if (pool_live) {
		obj_pool_stop(&pool);
	}
	if (!part->has_next) {
		free_temp_buffers();
	}
	return part;
}

void obj_destroy(raw_mesh_t *part) {
	free(part->posa);
	free(part->nora);
	free(part->texa);
	free(part->inda);
	free(part);
}
