#include "iron_array.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void *gpu_create_texture_from_bytes(void *buffer, int width, int height, int format);

#define SVG_PI       3.14159265358979323846f
#define SVG_KAPPA90  0.5522847493f
#define SVG_DPI      96.0f
#define SVG_MAX_ATTR 128
#define SVG_MAX_DASH 8

enum {
	SVG_PAINT_NONE,
	SVG_PAINT_COLOR,
	SVG_PAINT_LINEAR,
	SVG_PAINT_RADIAL
};
enum {
	SVG_SPREAD_PAD,
	SVG_SPREAD_REFLECT,
	SVG_SPREAD_REPEAT
};
enum {
	SVG_JOIN_MITER,
	SVG_JOIN_ROUND,
	SVG_JOIN_BEVEL
};
enum {
	SVG_CAP_BUTT,
	SVG_CAP_ROUND,
	SVG_CAP_SQUARE
};
enum {
	SVG_FILL_NONZERO,
	SVG_FILL_EVENODD
};
enum {
	SVG_U_USER,
	SVG_U_PX,
	SVG_U_PT,
	SVG_U_PC,
	SVG_U_MM,
	SVG_U_CM,
	SVG_U_IN,
	SVG_U_EM,
	SVG_U_EX,
	SVG_U_PCT
};
enum {
	SVG_ALIGN_NONE,
	SVG_ALIGN_MEET,
	SVG_ALIGN_SLICE
};
enum {
	SVG_PT_CORNER = 1,
	SVG_PT_BEVEL  = 2,
	SVG_PT_LEFT   = 4
};

typedef struct {
	float   val;
	uint8_t units;
} svg_coord_t;
typedef struct {
	uint32_t color;
	float    offset;
} svg_stop_t;

typedef struct svg_grad_def {
	char                 id[64], ref[64];
	uint8_t              type, spread, units, has_f;
	svg_coord_t          c[5];
	float                xform[6];
	svg_stop_t          *stops;
	int                  nstops;
	struct svg_grad_def *next;
} svg_grad_def_t;

typedef struct {
	float      xform[6], fx, fy;
	uint8_t    spread;
	int        nstops;
	svg_stop_t stops[1];
} svg_grad_t;

typedef struct {
	uint8_t     type;
	uint32_t    color;
	svg_grad_t *grad;
} svg_paint_t;
typedef struct svg_path {
	float           *pts;
	int              npts;
	uint8_t          closed;
	struct svg_path *next;
} svg_path_t;

typedef struct svg_shape {
	svg_paint_t       fill, stroke;
	float             opacity, stroke_w, dash_off, dashes[SVG_MAX_DASH], miter;
	uint8_t           ndash, join, cap, fill_rule, visible;
	svg_path_t       *paths;
	struct svg_shape *next;
} svg_shape_t;

typedef struct {
	float    xform[6], opacity, fill_op, stroke_op, stop_op, stop_off, stroke_w, dash_off, dashes[SVG_MAX_DASH], miter, font_size;
	uint32_t fill_col, stroke_col, stop_col;
	char     fill_grad[64], stroke_grad[64];
	uint8_t  ndash, join, cap, fill_rule, has_fill, has_stroke, visible;
} svg_attr_t;

typedef struct {
	svg_attr_t      attr[SVG_MAX_ATTR];
	int             attr_head, npts, cpts, defs_depth;
	float          *pts, width, height, vx, vy, vw, vh, ib[4], lb[4];
	svg_path_t     *plist;
	svg_shape_t    *shapes, *shapes_tail;
	svg_grad_def_t *grads;
	uint8_t         align_x, align_y, align_type, has_ib, has_lb;
} svg_parser_t;

typedef struct {
	float x0, y0, x1, y1;
	int   dir;
} svg_edge_t;
typedef struct {
	float   x, y, dx, dy, dmx, dmy;
	uint8_t flags;
} svg_pt_t;

typedef struct {
	svg_edge_t *edges;
	svg_pt_t   *pts, *pts2;
	float      *accum;
	uint8_t    *dst;
	int         nedges, cedges, npts, cpts, npts2, cpts2, caccum, w, h;
} svg_rast_t;

static inline int svg_isspace(char c) {
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}
static inline int svg_isdigit(char c) {
	return c >= '0' && c <= '9';
}
static inline float svg_minf(float a, float b) {
	return a < b ? a : b;
}
static inline float svg_maxf(float a, float b) {
	return a > b ? a : b;
}
static inline float svg_clampf(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}
static inline int svg_div255(int x) {
	return ((x + 1) * 257) >> 16;
}

static uint32_t svg_rgb(int r, int g, int b) {
	r = r < 0 ? 0 : (r > 255 ? 255 : r);
	g = g < 0 ? 0 : (g > 255 ? 255 : g);
	b = b < 0 ? 0 : (b > 255 ? 255 : b);
	return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16);
}

static void xf_id(float *t) {
	t[0] = t[3] = 1;
	t[1] = t[2] = t[4] = t[5] = 0;
}

static void xf_mul(float *t, const float *s) {
	float t0 = t[0] * s[0] + t[1] * s[2], t2 = t[2] * s[0] + t[3] * s[2], t4 = t[4] * s[0] + t[5] * s[2] + s[4];
	t[1] = t[0] * s[1] + t[1] * s[3];
	t[3] = t[2] * s[1] + t[3] * s[3];
	t[5] = t[4] * s[1] + t[5] * s[3] + s[5];
	t[0] = t0;
	t[2] = t2;
	t[4] = t4;
}

static void xf_premul(float *t, const float *s) {
	float r[6];
	memcpy(r, s, sizeof(r));
	xf_mul(r, t);
	memcpy(t, r, sizeof(r));
}

static void xf_inv(float *inv, const float *t) {
	double det = (double)t[0] * t[3] - (double)t[2] * t[1];
	if (det > -1e-6 && det < 1e-6) {
		xf_id(inv);
		return;
	}
	double id = 1.0 / det;
	inv[0]    = (float)(t[3] * id);
	inv[2]    = (float)(-t[2] * id);
	inv[4]    = (float)(((double)t[2] * t[5] - (double)t[3] * t[4]) * id);
	inv[1]    = (float)(-t[1] * id);
	inv[3]    = (float)(t[0] * id);
	inv[5]    = (float)(((double)t[1] * t[4] - (double)t[0] * t[5]) * id);
}

static float svg_parse_float(const char **sp) {
	const char *s = *sp;
	double      v = 0.0, sign = (*s == '-') ? (s++, -1.0) : ((*s == '+') ? (s++, 1.0) : 1.0);
	while (svg_isdigit(*s))
		v = v * 10.0 + (*s++ - '0');
	if (*s == '.') {
		double f = 0.1;
		for (s++; svg_isdigit(*s); f *= 0.1)
			v += (*s++ - '0') * f;
	}
	if (*s == 'e' || *s == 'E') {
		const char *e  = s + 1;
		int         es = (*e == '-') ? (e++, -1) : ((*e == '+') ? (e++, 1) : 1), ev = 0;
		if (svg_isdigit(*e)) {
			while (svg_isdigit(*e))
				ev = ev * 10 + (*e++ - '0');
			v *= pow(10.0, (double)(es * ev));
			s = e;
		}
	}
	*sp = s;
	return (float)(v * sign);
}

static float svg_atof(const char *s) {
	while (svg_isspace(*s))
		s++;
	return svg_parse_float(&s);
}

// 148 standard SVG named colors (packed, zero relocations)
static const char svg_cnames[] =
    "aliceblue\0antiquewhite\0aqua\0aquamarine\0azure\0beige\0bisque\0black\0blanchedalmond\0blue\0blueviolet\0brown\0burlywood\0cadetblue\0chartreuse\0"
    "chocolate\0coral\0cornflowerblue\0cornsilk\0crimson\0cyan\0darkblue\0darkcyan\0darkgoldenrod\0darkgray\0darkgreen\0darkgrey\0darkkhaki\0darkmagenta\0"
    "darkolivegreen\0darkorange\0darkorchid\0darkred\0darksalmon\0darkseagreen\0darkslateblue\0darkslategray\0darkslategrey\0darkturquoise\0darkviolet\0"
    "deeppink\0deepskyblue\0dimgray\0dimgrey\0dodgerblue\0firebrick\0floralwhite\0forestgreen\0fuchsia\0gainsboro\0ghostwhite\0gold\0goldenrod\0gray\0"
    "green\0greenyellow\0grey\0honeydew\0hotpink\0indianred\0indigo\0ivory\0khaki\0lavender\0lavenderblush\0lawngreen\0lemonchiffon\0lightblue\0lightcoral\0"
    "lightcyan\0lightgoldenrodyellow\0lightgray\0lightgreen\0lightgrey\0lightpink\0lightsalmon\0lightseagreen\0lightskyblue\0lightslategray\0lightslategrey\0"
    "lightsteelblue\0lightyellow\0lime\0limegreen\0linen\0magenta\0maroon\0mediumaquamarine\0mediumblue\0mediumorchid\0mediumpurple\0mediumseagreen\0"
    "mediumslateblue\0mediumspringgreen\0mediumturquoise\0mediumvioletred\0midnightblue\0mintcream\0mistyrose\0moccasin\0navajowhite\0navy\0oldlace\0"
    "olive\0olivedrab\0orange\0orangered\0orchid\0palegoldenrod\0palegreen\0paleturquoise\0palevioletred\0papayawhip\0peachpuff\0peru\0pink\0plum\0"
    "powderblue\0purple\0red\0rosybrown\0royalblue\0saddlebrown\0salmon\0sandybrown\0seagreen\0seashell\0sienna\0silver\0skyblue\0slateblue\0slategray\0"
    "slategrey\0snow\0springgreen\0steelblue\0tan\0teal\0thistle\0tomato\0turquoise\0violet\0wheat\0white\0whitesmoke\0yellow\0yellowgreen\0";

static const uint32_t svg_cvals[] = {
    0xf0f8ff, 0xfaebd7, 0x00ffff, 0x7fffd4, 0xf0ffff, 0xf5f5dc, 0xffe4c4, 0x000000, 0xffebcd, 0x0000ff, 0x8a2be2, 0xa52a2a, 0xdeb887, 0x5f9ea0, 0x7fff00,
    0xd2691e, 0xff7f50, 0x6495ed, 0xfff8dc, 0xdc143c, 0x00ffff, 0x00008b, 0x008b8b, 0xb8860b, 0xa9a9a9, 0x006400, 0xa9a9a9, 0xbdb76b, 0x8b008b, 0x556b2f,
    0xff8c00, 0x9932cc, 0x8b0000, 0xe9967a, 0x8fbc8f, 0x483d8b, 0x2f4f4f, 0x2f4f4f, 0x00ced1, 0x9400d3, 0xff1493, 0x00bfff, 0x696969, 0x696969, 0x1e90ff,
    0xb22222, 0xfffaf0, 0x228b22, 0xff00ff, 0xdcdcdc, 0xf8f8ff, 0xffd700, 0xdaa520, 0x808080, 0x008000, 0xadff2f, 0x808080, 0xf0fff0, 0xff69b4, 0xcd5c5c,
    0x4b0082, 0xfffff0, 0xf0e68c, 0xe6e6fa, 0xfff0f5, 0x7cfc00, 0xfffacd, 0xadd8e6, 0xf08080, 0xe0ffff, 0xfafad2, 0xd3d3d3, 0x90ee90, 0xd3d3d3, 0xffb6c1,
    0xffa07a, 0x20b2aa, 0x87cefa, 0x778899, 0x778899, 0xb0c4de, 0xffffe0, 0x00ff00, 0x32cd32, 0xfaf0e6, 0xff00ff, 0x800000, 0x66cdaa, 0x0000cd, 0xba55d3,
    0x9370db, 0x3cb371, 0x7b68ee, 0x00fa9a, 0x48d1cc, 0xc71585, 0x191970, 0xf5fffa, 0xffe4e1, 0xffe4b5, 0xffdead, 0x000080, 0xfdf5e6, 0x808000, 0x6b8e23,
    0xffa500, 0xff4500, 0xda70d6, 0xeee8aa, 0x98fb98, 0xafeeee, 0xdb7093, 0xffefd5, 0xffdab9, 0xcd853f, 0xffc0cb, 0xdda0dd, 0xb0e0e6, 0x800080, 0xff0000,
    0xbc8f8f, 0x4169e1, 0x8b4513, 0xfa8072, 0xf4a460, 0x2e8b57, 0xfff5ee, 0xa0522d, 0xc0c0c0, 0x87ceeb, 0x6a5acd, 0x708090, 0x708090, 0xfffafa, 0x00ff7f,
    0x4682b4, 0xd2b48c, 0x008080, 0xd8bfd8, 0xff6347, 0x40e0d0, 0xee82ee, 0xf5deb3, 0xffffff, 0xf5f5f5, 0xffff00, 0x9acd32,
};

static uint32_t svg_parse_color(const char *s) {
	while (svg_isspace(*s))
		s++;
	if (*s == '#') {
		int n = 0;
		for (s++; s[n] && !svg_isspace(s[n]); n++)
			;
		uint32_t c = (uint32_t)strtoul(s, NULL, 16);
		if (n == 3)
			c = ((c & 0xf) | ((c & 0xf0) << 4) | ((c & 0xf00) << 8)) * 17u;
		else if (n != 6)
			c = 0;
		return svg_rgb((int)(c >> 16) & 255, (int)(c >> 8) & 255, (int)c & 255);
	}
	if (strncmp(s, "rgb(", 4) == 0) {
		float v[3] = {0};
		int   pct  = 0;
		s += 4;
		for (int i = 0; i < 3; i++) {
			while (svg_isspace(*s) || *s == ',')
				s++;
			v[i] = svg_parse_float(&s);
			if (*s == '%') {
				pct |= (i == 0);
				s++;
			}
		}
		float m = pct ? 2.55f : 1.0f;
		return svg_rgb((int)(v[0] * m), (int)(v[1] * m), (int)(v[2] * m));
	}
	const char *p = svg_cnames;
	for (int i = 0; *p; i++, p += strlen(p) + 1)
		if (strcmp(s, p) == 0) {
			uint32_t c = svg_cvals[i];
			return svg_rgb((int)(c >> 16) & 255, (int)(c >> 8) & 255, (int)c & 255);
		}
	return svg_rgb(128, 128, 128);
}

static svg_coord_t svg_parse_coord_raw(const char *s) {
	while (svg_isspace(*s))
		s++;
	svg_coord_t       c   = {svg_parse_float(&s), SVG_U_USER};
	static const char u[] = "pxptpcmmcm"
	                        "in"
	                        "emex";
	if (*s == '%')
		c.units = SVG_U_PCT;
	else
		for (int i = 0; i < 8; i++)
			if (s[0] == u[i * 2] && s[1] == u[i * 2 + 1]) {
				c.units = (uint8_t)(i + 1);
				break;
			}
	return c;
}

static float svg_to_px(svg_parser_t *p, svg_coord_t c, float orig, float len) {
	static const float k[] = {1, 1, SVG_DPI / 72.0f, SVG_DPI / 6.0f, SVG_DPI / 25.4f, SVG_DPI / 2.54f, SVG_DPI};
	if (c.units < 7)
		return c.val * k[c.units];
	return c.units == SVG_U_PCT ? orig + c.val * 0.01f * len : c.val * p->attr[p->attr_head].font_size * (c.units == SVG_U_EX ? 0.52f : 1.0f);
}

static float svg_coord(svg_parser_t *p, const char *s, float orig, float len) {
	return svg_to_px(p, svg_parse_coord_raw(s), orig, len);
}
static float svg_view_len(svg_parser_t *p) {
	return sqrtf(p->vw * p->vw + p->vh * p->vh) * 0.70710678f;
}

static void svg_accum_curve_bounds(float *b, uint8_t *has, const float *c) {
	float cb[4] = {svg_minf(c[0], c[6]), svg_minf(c[1], c[7]), svg_maxf(c[0], c[6]), svg_maxf(c[1], c[7])};
	if (c[2] < cb[0] || c[2] > cb[2] || c[3] < cb[1] || c[3] > cb[3] || c[4] < cb[0] || c[4] > cb[2] || c[5] < cb[1] || c[5] > cb[3]) {
		for (int i = 0; i < 2; i++) {
			double p0 = c[i], p1 = c[2 + i], p2 = c[4 + i], p3 = c[6 + i];
			double A = -3 * p0 + 9 * p1 - 9 * p2 + 3 * p3, B = 6 * p0 - 12 * p1 + 6 * p2, C = 3 * (p1 - p0), roots[2];
			int    nr = 0;
			if (fabs(A) < 1e-12) {
				if (fabs(B) > 1e-12)
					roots[nr++] = -C / B;
			}
			else if (B * B - 4 * A * C > 1e-12) {
				double sq   = sqrt(B * B - 4 * A * C);
				roots[nr++] = (-B + sq) / (2 * A);
				roots[nr++] = (-B - sq) / (2 * A);
			}
			for (int j = 0; j < nr; j++) {
				double t = roots[j], it = 1.0 - t;
				if (t > 1e-12 && t < 1.0 - 1e-12) {
					float v   = (float)(it * it * it * p0 + 3 * it * it * t * p1 + 3 * it * t * t * p2 + t * t * t * p3);
					cb[i]     = svg_minf(cb[i], v);
					cb[2 + i] = svg_maxf(cb[2 + i], v);
				}
			}
		}
	}
	if (!*has) {
		memcpy(b, cb, sizeof(cb));
		*has = 1;
	}
	else {
		b[0] = svg_minf(b[0], cb[0]);
		b[1] = svg_minf(b[1], cb[1]);
		b[2] = svg_maxf(b[2], cb[2]);
		b[3] = svg_maxf(b[3], cb[3]);
	}
}

static void svg_add_pt(svg_parser_t *p, float x, float y) {
	if (p->npts + 1 > p->cpts) {
		p->cpts = p->cpts ? p->cpts * 2 : 16;
		p->pts  = (float *)realloc(p->pts, (size_t)p->cpts * 2 * sizeof(float));
		if (!p->pts)
			return;
	}
	p->pts[p->npts * 2]     = x;
	p->pts[p->npts * 2 + 1] = y;
	p->npts++;
}

static void svg_move_to(svg_parser_t *p, float x, float y) {
	if (p->npts > 0) {
		p->pts[(p->npts - 1) * 2]     = x;
		p->pts[(p->npts - 1) * 2 + 1] = y;
	}
	else
		svg_add_pt(p, x, y);
}

static void svg_cubic_to(svg_parser_t *p, float x1, float y1, float x2, float y2, float x3, float y3) {
	svg_add_pt(p, x1, y1);
	svg_add_pt(p, x2, y2);
	svg_add_pt(p, x3, y3);
}

static void svg_line_to(svg_parser_t *p, float x, float y) {
	if (p->npts <= 0)
		return;
	float px = p->pts[(p->npts - 1) * 2], py = p->pts[(p->npts - 1) * 2 + 1], dx = (x - px) / 3.0f, dy = (y - py) / 3.0f;
	svg_cubic_to(p, px + dx, py + dy, x - dx, y - dy, x, y);
}

static void svg_add_path(svg_parser_t *p, uint8_t closed) {
	if (p->npts < 4)
		return;
	if (closed)
		svg_line_to(p, p->pts[0], p->pts[1]);
	svg_path_t *pa = (svg_path_t *)calloc(1, sizeof(svg_path_t));
	if (!pa || !(pa->pts = (float *)malloc((size_t)p->npts * 2 * sizeof(float)))) {
		free(pa);
		return;
	}
	pa->closed    = closed;
	pa->npts      = p->npts;
	svg_attr_t *a = &p->attr[p->attr_head];
	if (a->has_fill == 2 || a->has_stroke == 2)
		for (int i = 0; i < p->npts - 1; i += 3)
			svg_accum_curve_bounds(p->lb, &p->has_lb, &p->pts[i * 2]);
	for (int i = 0; i < p->npts; i++) {
		float x = p->pts[i * 2], y = p->pts[i * 2 + 1];
		pa->pts[i * 2]     = x * a->xform[0] + y * a->xform[2] + a->xform[4];
		pa->pts[i * 2 + 1] = x * a->xform[1] + y * a->xform[3] + a->xform[5];
	}
	for (int i = 0; i < pa->npts - 1; i += 3)
		svg_accum_curve_bounds(p->ib, &p->has_ib, &pa->pts[i * 2]);
	pa->next = p->plist;
	p->plist = pa;
}

static svg_grad_def_t *svg_find_grad(svg_parser_t *p, const char *id) {
	if (id && *id)
		for (svg_grad_def_t *g = p->grads; g; g = g->next)
			if (strcmp(g->id, id) == 0)
				return g;
	return NULL;
}

static svg_grad_t *svg_create_grad(svg_parser_t *p, const char *id, uint8_t *type_out) {
	svg_grad_def_t *d = svg_find_grad(p, id), *ref = d;
	svg_stop_t     *stops  = NULL;
	int             nstops = 0;
	for (int k = 0; ref && k < 16; k++, ref = svg_find_grad(p, ref->ref))
		if (ref->stops) {
			stops  = ref->stops;
			nstops = ref->nstops;
			break;
		}
	svg_grad_t *g;
	if (!d || !stops || nstops <= 0 || !(g = (svg_grad_t *)calloc(1, sizeof(svg_grad_t) + sizeof(svg_stop_t) * (size_t)(nstops - 1))))
		return NULL;
	float ox = d->units ? p->lb[0] : p->vx, oy = d->units ? p->lb[1] : p->vy;
	float sw = d->units ? p->lb[2] - p->lb[0] : p->vw, sh = d->units ? p->lb[3] - p->lb[1] : p->vh;
	if (d->type == SVG_PAINT_LINEAR) {
		float x1 = svg_to_px(p, d->c[0], ox, sw), y1 = svg_to_px(p, d->c[1], oy, sh);
		float dx = svg_to_px(p, d->c[2], ox, sw) - x1, dy = svg_to_px(p, d->c[3], oy, sh) - y1;
		float m[6] = {dy, -dx, dx, dy, x1, y1};
		memcpy(g->xform, m, sizeof(m));
	}
	else {
		float cx = svg_to_px(p, d->c[0], ox, sw), cy = svg_to_px(p, d->c[1], oy, sh);
		float r    = svg_to_px(p, d->c[2], 0, sqrtf(sw * sw + sh * sh) * 0.70710678f);
		float m[6] = {r, 0, 0, r, cx, cy};
		memcpy(g->xform, m, sizeof(m));
		if (d->has_f && r > 1e-6f) {
			g->fx    = ((d->has_f & 1 ? svg_to_px(p, d->c[3], ox, sw) : cx) - cx) / r;
			g->fy    = ((d->has_f & 2 ? svg_to_px(p, d->c[4], oy, sh) : cy) - cy) / r;
			float fl = g->fx * g->fx + g->fy * g->fy;
			if (fl > 0.998f) {
				float s = 0.999f / sqrtf(fl);
				g->fx *= s;
				g->fy *= s;
			}
		}
	}
	xf_mul(g->xform, d->xform);
	xf_mul(g->xform, p->attr[p->attr_head].xform);
	g->spread = d->spread;
	g->nstops = nstops;
	memcpy(g->stops, stops, (size_t)nstops * sizeof(svg_stop_t));
	*type_out = d->type;
	return g;
}

static void svg_add_shape(svg_parser_t *p) {
	svg_shape_t *sh;
	if (!p->plist || !(sh = (svg_shape_t *)calloc(1, sizeof(svg_shape_t))))
		return;
	svg_attr_t *a  = &p->attr[p->attr_head];
	float       sc = (sqrtf(a->xform[0] * a->xform[0] + a->xform[2] * a->xform[2]) + sqrtf(a->xform[1] * a->xform[1] + a->xform[3] * a->xform[3])) * 0.5f;
	sh->stroke_w   = a->stroke_w * sc;
	sh->dash_off   = a->dash_off * sc;
	sh->ndash      = a->ndash;
	for (int i = 0; i < a->ndash; i++)
		sh->dashes[i] = a->dashes[i] * sc;
	sh->join      = a->join;
	sh->cap       = a->cap;
	sh->miter     = a->miter;
	sh->fill_rule = a->fill_rule;
	sh->opacity   = a->opacity;
	sh->visible   = a->visible;
	sh->paths     = p->plist;
	p->plist      = NULL;
	if (a->has_fill == 1)
		sh->fill = (svg_paint_t){SVG_PAINT_COLOR, a->fill_col | ((uint32_t)(a->fill_op * 255.0f) << 24), NULL};
	else if (a->has_fill == 2)
		sh->fill.grad = svg_create_grad(p, a->fill_grad, &sh->fill.type);
	if (a->has_stroke == 1)
		sh->stroke = (svg_paint_t){SVG_PAINT_COLOR, a->stroke_col | ((uint32_t)(a->stroke_op * 255.0f) << 24), NULL};
	else if (a->has_stroke == 2)
		sh->stroke.grad = svg_create_grad(p, a->stroke_grad, &sh->stroke.type);
	if (!p->shapes)
		p->shapes = sh;
	else
		p->shapes_tail->next = sh;
	p->shapes_tail = sh;
}

static void svg_parse_transform(float *xf, const char *s) {
	static const char *ops[6] = {"matrix", "translate", "scale", "rotate", "skewX", "skewY"};
	xf_id(xf);
	while (*s) {
		int op = -1;
		for (int i = 0; i < 6; i++)
			if (strncmp(s, ops[i], strlen(ops[i])) == 0) {
				op = i;
				s += strlen(ops[i]);
				break;
			}
		if (op < 0) {
			s++;
			continue;
		}
		while (*s && *s != '(')
			s++;
		if (!*s)
			break;
		float a[6] = {0}, t[6];
		int   na   = 0;
		for (s++; *s && *s != ')';)
			if (*s == '-' || *s == '+' || *s == '.' || svg_isdigit(*s)) {
				float v = svg_parse_float(&s);
				if (na < 6)
					a[na++] = v;
			}
			else
				s++;
		if (*s == ')')
			s++;
		xf_id(t);
		if (op == 0 && na == 6)
			memcpy(t, a, sizeof(t));
		else if (op == 1 && na >= 1) {
			t[4] = a[0];
			t[5] = na > 1 ? a[1] : 0;
		}
		else if (op == 2 && na >= 1) {
			t[0] = a[0];
			t[3] = na > 1 ? a[1] : a[0];
		}
		else if (op == 3 && na >= 1) {
			float rad = a[0] * (SVG_PI / 180.0f), cs = cosf(rad), sn = sinf(rad);
			t[0] = t[3] = cs;
			t[1]        = sn;
			t[2]        = -sn;
			if (na >= 3) {
				t[4] = a[1] - a[1] * cs + a[2] * sn;
				t[5] = a[2] - a[1] * sn - a[2] * cs;
			}
		}
		else if (op == 4 && na >= 1)
			t[2] = tanf(a[0] * (SVG_PI / 180.0f));
		else if (op == 5 && na >= 1)
			t[1] = tanf(a[0] * (SVG_PI / 180.0f));
		xf_premul(xf, t);
	}
}

static void svg_parse_paint_attr(const char *v, uint8_t *has, uint32_t *col, char *grad) {
	if (strcmp(v, "none") == 0)
		*has = 0;
	else if (strncmp(v, "url(", 4) == 0) {
		*has = 2;
		v += 4;
		while (svg_isspace(*v) || *v == '\'' || *v == '"')
			v++;
		if (*v == '#')
			v++;
		int i = 0;
		while (i < 63 && *v && *v != ')' && *v != '\'' && *v != '"')
			grad[i++] = *v++;
		grad[i] = '\0';
	}
	else {
		*has = 1;
		*col = svg_parse_color(v);
	}
}

static int svg_parse_attr(svg_parser_t *p, const char *k, const char *v) {
	svg_attr_t *a = &p->attr[p->attr_head];
	if (strcmp(k, "style") == 0) {
		while (*v) {
			while (*v && svg_isspace(*v))
				v++;
			const char *st = v;
			while (*v && *v != ';')
				v++;
			const char *en = v, *col = st;
			while (en > st && (en[-1] == ';' || svg_isspace(en[-1])))
				en--;
			while (col < en && *col != ':')
				col++;
			if (col < en) {
				const char *ne = col, *vs = col + 1;
				while (ne > st && svg_isspace(ne[-1]))
					ne--;
				while (vs < en && svg_isspace(*vs))
					vs++;
				char nb[128], vb[256];
				int  nn = (int)(ne - st) > 127 ? 127 : (int)(ne - st), nv = (int)(en - vs) > 255 ? 255 : (int)(en - vs);
				memcpy(nb, st, (size_t)nn);
				nb[nn] = '\0';
				memcpy(vb, vs, (size_t)nv);
				vb[nv] = '\0';
				svg_parse_attr(p, nb, vb);
			}
			if (*v)
				v++;
		}
	}
	else if (strcmp(k, "display") == 0) {
		if (strcmp(v, "none") == 0)
			a->visible = 0;
	}
	else if (strcmp(k, "fill") == 0)
		svg_parse_paint_attr(v, &a->has_fill, &a->fill_col, a->fill_grad);
	else if (strcmp(k, "stroke") == 0)
		svg_parse_paint_attr(v, &a->has_stroke, &a->stroke_col, a->stroke_grad);
	else if (strcmp(k, "opacity") == 0)
		a->opacity = svg_clampf(svg_atof(v), 0, 1);
	else if (strcmp(k, "fill-opacity") == 0)
		a->fill_op = svg_clampf(svg_atof(v), 0, 1);
	else if (strcmp(k, "stroke-opacity") == 0)
		a->stroke_op = svg_clampf(svg_atof(v), 0, 1);
	else if (strcmp(k, "stroke-width") == 0)
		a->stroke_w = svg_coord(p, v, 0, svg_view_len(p));
	else if (strcmp(k, "stroke-dashoffset") == 0)
		a->dash_off = svg_coord(p, v, 0, svg_view_len(p));
	else if (strcmp(k, "stroke-dasharray") == 0) {
		a->ndash = 0;
		if (v[0] != 'n') {
			float sum = 0, vl = svg_view_len(p);
			for (const char *s = v; *s && a->ndash < SVG_MAX_DASH;) {
				while (*s && (svg_isspace(*s) || *s == ','))
					s++;
				if (!*s)
					break;
				const char *st = s;
				while (*s && !svg_isspace(*s) && *s != ',')
					s++;
				char tmp[64];
				int  n = (int)(s - st) > 63 ? 63 : (int)(s - st);
				memcpy(tmp, st, (size_t)n);
				tmp[n] = '\0';
				sum += (a->dashes[a->ndash++] = fabsf(svg_coord(p, tmp, 0, vl)));
			}
			if (sum <= 1e-6f)
				a->ndash = 0;
		}
	}
	else if (strcmp(k, "stroke-linecap") == 0)
		a->cap = strcmp(v, "round") == 0 ? SVG_CAP_ROUND : (strcmp(v, "square") == 0 ? SVG_CAP_SQUARE : SVG_CAP_BUTT);
	else if (strcmp(k, "stroke-linejoin") == 0)
		a->join = strcmp(v, "round") == 0 ? SVG_JOIN_ROUND : (strcmp(v, "bevel") == 0 ? SVG_JOIN_BEVEL : SVG_JOIN_MITER);
	else if (strcmp(k, "stroke-miterlimit") == 0)
		a->miter = svg_maxf(0, svg_atof(v));
	else if (strcmp(k, "fill-rule") == 0)
		a->fill_rule = strcmp(v, "evenodd") == 0 ? SVG_FILL_EVENODD : SVG_FILL_NONZERO;
	else if (strcmp(k, "font-size") == 0)
		a->font_size = svg_coord(p, v, 0, svg_view_len(p));
	else if (strcmp(k, "transform") == 0) {
		float t[6];
		svg_parse_transform(t, v);
		xf_premul(a->xform, t);
	}
	else if (strcmp(k, "stop-color") == 0)
		a->stop_col = svg_parse_color(v);
	else if (strcmp(k, "stop-opacity") == 0)
		a->stop_op = svg_clampf(svg_atof(v), 0, 1);
	else if (strcmp(k, "offset") == 0)
		a->stop_off = svg_coord(p, v, 0, 1);
	else
		return 0;
	return 1;
}

static float svg_vecang(float ux, float uy, float vx, float vy) {
	return (ux * vy < uy * vx ? -1.0f : 1.0f) * acosf(svg_clampf((ux * vx + uy * vy) / (sqrtf(ux * ux + uy * uy) * sqrtf(vx * vx + vy * vy)), -1, 1));
}

static void svg_arc_to(svg_parser_t *p, float *cpx, float *cpy, const float *a, int rel) {
	float rx = fabsf(a[0]), ry = fabsf(a[1]), rotx = a[2] * (SVG_PI / 180.0f);
	int   fa = fabsf(a[3]) > 1e-6f, fs = fabsf(a[4]) > 1e-6f;
	float x1 = *cpx, y1 = *cpy, x2 = rel ? x1 + a[5] : a[5], y2 = rel ? y1 + a[6] : a[6], dx = x1 - x2, dy = y1 - y2;
	if (sqrtf(dx * dx + dy * dy) < 1e-6f || rx < 1e-6f || ry < 1e-6f) {
		svg_line_to(p, x2, y2);
		*cpx = x2;
		*cpy = y2;
		return;
	}
	float sr = sinf(rotx), cr = cosf(rotx), x1p = cr * dx * 0.5f + sr * dy * 0.5f, y1p = -sr * dx * 0.5f + cr * dy * 0.5f;
	float lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
	if (lam > 1.0f) {
		lam = sqrtf(lam);
		rx *= lam;
		ry *= lam;
	}
	float rx2 = rx * rx, ry2 = ry * ry, x1p2 = x1p * x1p, y1p2 = y1p * y1p;
	float sa = rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2, sb = rx2 * y1p2 + ry2 * x1p2;
	float s   = ((sa > 0 && sb > 0) ? sqrtf(sa / sb) : 0) * (fa == fs ? -1.0f : 1.0f);
	float cxp = s * rx * y1p / ry, cyp = -s * ry * x1p / rx;
	float cx = (x1 + x2) * 0.5f + cr * cxp - sr * cyp, cy = (y1 + y2) * 0.5f + sr * cxp + cr * cyp;
	float ux = (x1p - cxp) / rx, uy = (y1p - cyp) / ry, vx = (-x1p - cxp) / rx, vy = (-y1p - cyp) / ry;
	float a1 = svg_vecang(1, 0, ux, uy), da = svg_vecang(ux, uy, vx, vy);
	da += (!fs && da > 0) ? -2 * SVG_PI : ((fs && da < 0) ? 2 * SVG_PI : 0);
	int   nd  = (int)(fabsf(da) / (SVG_PI * 0.5f) + 1.0f);
	float hda = (da / (float)nd) * 0.5f, kap = fabsf(4.0f / 3.0f * (1.0f - cosf(hda)) / sinf(hda)) * (da < 0 ? -1.0f : 1.0f);
	float px = 0, py = 0, ptx = 0, pty = 0;
	for (int i = 0; i <= nd; i++) {
		float ang = a1 + da * ((float)i / (float)nd), ca = cosf(ang), sa2 = sinf(ang);
		float lx = ca * rx, ly = sa2 * ry, tx = -sa2 * rx * kap, ty = ca * ry * kap;
		float x = cr * lx - sr * ly + cx, y = sr * lx + cr * ly + cy, gx = cr * tx - sr * ty, gy = sr * tx + cr * ty;
		if (i > 0)
			svg_cubic_to(p, px + ptx, py + pty, x - gx, y - gy, x, y);
		px  = x;
		py  = y;
		ptx = gx;
		pty = gy;
	}
	*cpx = x2;
	*cpy = y2;
}

static void svg_parse_path(svg_parser_t *p, const char **attr) {
	const char *s = NULL;
	for (int i = 0; attr[i]; i += 2)
		if (strcmp(attr[i], "d") == 0)
			s = attr[i + 1];
		else
			svg_parse_attr(p, attr[i], attr[i + 1]);
	if (!s)
		return;
	p->npts     = 0;
	p->has_lb   = 0;
	char    cmd = 0;
	float   cpx = 0, cpy = 0, cpx2 = 0, cpy2 = 0, a[8];
	int     na = 0, ra = 0;
	uint8_t closed = 0;
	while (*s) {
		while (*s && (svg_isspace(*s) || *s == ','))
			s++;
		if (!*s)
			break;
		if (*s == '-' || *s == '+' || *s == '.' || svg_isdigit(*s)) {
			float v = ((cmd | 32) == 'a' && (na == 3 || na == 4) && (*s == '0' || *s == '1') && s[1] != '.') ? (float)(*s++ - '0') : svg_parse_float(&s);
			if (na < 8)
				a[na++] = v;
			if (na >= ra && ra > 0) {
				int  rel = cmd >= 'a';
				char lc  = cmd | 32;
				if (lc == 'm' || lc == 'l') {
					cpx = (rel ? cpx : 0) + a[0];
					cpy = (rel ? cpy : 0) + a[1];
					if (lc == 'm') {
						svg_move_to(p, cpx, cpy);
						cmd = rel ? 'l' : 'L';
					}
					else
						svg_line_to(p, cpx, cpy);
					cpx2 = cpx;
					cpy2 = cpy;
				}
				else if (lc == 'h' || lc == 'v') {
					*(lc == 'h' ? &cpx : &cpy) = (rel ? *(lc == 'h' ? &cpx : &cpy) : 0) + a[0];
					svg_line_to(p, cpx, cpy);
					cpx2 = cpx;
					cpy2 = cpy;
				}
				else if (lc == 'c' || lc == 's' || lc == 'q' || lc == 't') {
					int   sh = (lc == 's' || lc == 't'), o = sh ? 0 : 2;
					float x1 = sh ? 2 * cpx - cpx2 : (rel ? cpx + a[0] : a[0]);
					float y1 = sh ? 2 * cpy - cpy2 : (rel ? cpy + a[1] : a[1]);
					if (lc == 'c' || lc == 's') {
						float x2 = (rel ? cpx : 0) + a[o], y2 = (rel ? cpy : 0) + a[o + 1];
						float x3 = (rel ? cpx : 0) + a[o + 2], y3 = (rel ? cpy : 0) + a[o + 3];
						svg_cubic_to(p, x1, y1, x2, y2, x3, y3);
						cpx2 = x2;
						cpy2 = y2;
						cpx  = x3;
						cpy  = y3;
					}
					else {
						float x3 = (rel ? cpx : 0) + a[o], y3 = (rel ? cpy : 0) + a[o + 1];
						svg_cubic_to(p, cpx + 2.0f / 3.0f * (x1 - cpx), cpy + 2.0f / 3.0f * (y1 - cpy), x3 + 2.0f / 3.0f * (x1 - x3),
						             y3 + 2.0f / 3.0f * (y1 - y3), x3, y3);
						cpx2 = x1;
						cpy2 = y1;
						cpx  = x3;
						cpy  = y3;
					}
				}
				else if (lc == 'a') {
					svg_arc_to(p, &cpx, &cpy, a, rel);
					cpx2 = cpx;
					cpy2 = cpy;
				}
				na = 0;
			}
		}
		else {
			cmd     = *s++;
			char lc = cmd | 32;
			ra = (lc == 'h' || lc == 'v') ? 1 : (lc == 'm' || lc == 'l' || lc == 't') ? 2 : (lc == 'q' || lc == 's') ? 4 : lc == 'c' ? 6 : lc == 'a' ? 7 : 0;
			if (lc == 'm' || lc == 'z') {
				if (p->npts > 0) {
					if (lc == 'z') {
						cpx = cpx2 = p->pts[0];
						cpy = cpy2 = p->pts[1];
					}
					svg_add_path(p, lc == 'z' ? 1 : closed);
				}
				p->npts = 0;
				if (lc == 'z')
					svg_move_to(p, cpx, cpy);
				closed = 0;
				na     = 0;
			}
		}
	}
	if (p->npts > 0)
		svg_add_path(p, closed);
	svg_add_shape(p);
}

static void svg_parse_shape_el(svg_parser_t *p, const char *el, const char **attr) {
	p->npts          = 0;
	p->has_lb        = 0;
	float       v[7] = {0, 0, 0, 0, -1, -1, 0}; // 0:x/cx/x1 1:y/cy/y1 2:w/x2 3:h/y2 4:rx 5:ry 6:r
	const char *pts  = NULL;
	for (int i = 0; attr[i]; i += 2) {
		if (svg_parse_attr(p, attr[i], attr[i + 1]))
			continue;
		const char *k = attr[i], *s = attr[i + 1];
		if (strcmp(k, "x") == 0 || strcmp(k, "cx") == 0 || strcmp(k, "x1") == 0)
			v[0] = svg_coord(p, s, p->vx, p->vw);
		else if (strcmp(k, "y") == 0 || strcmp(k, "cy") == 0 || strcmp(k, "y1") == 0)
			v[1] = svg_coord(p, s, p->vy, p->vh);
		else if (strcmp(k, "width") == 0)
			v[2] = svg_coord(p, s, 0, p->vw);
		else if (strcmp(k, "height") == 0)
			v[3] = svg_coord(p, s, 0, p->vh);
		else if (strcmp(k, "x2") == 0)
			v[2] = svg_coord(p, s, p->vx, p->vw);
		else if (strcmp(k, "y2") == 0)
			v[3] = svg_coord(p, s, p->vy, p->vh);
		else if (strcmp(k, "rx") == 0)
			v[4] = fabsf(svg_coord(p, s, 0, p->vw));
		else if (strcmp(k, "ry") == 0)
			v[5] = fabsf(svg_coord(p, s, 0, p->vh));
		else if (strcmp(k, "r") == 0)
			v[6] = fabsf(svg_coord(p, s, 0, svg_view_len(p)));
		else if (strcmp(k, "points") == 0)
			pts = s;
	}
	if (el[0] == 'r' || el[0] == 'c' || el[0] == 'e') { // rect / circle / ellipse (unified)
		float x, y, w, h, rx, ry;
		if (el[0] == 'r') {
			x  = v[0];
			y  = v[1];
			w  = v[2];
			h  = v[3];
			rx = v[4] < 0 && v[5] > 0 ? v[5] : v[4];
			ry = v[5] < 0 && v[4] > 0 ? v[4] : v[5];
			rx = svg_clampf(rx, 0, w * 0.5f);
			ry = svg_clampf(ry, 0, h * 0.5f);
			if (w == 0 || h == 0)
				return;
		}
		else {
			rx = el[0] == 'c' ? v[6] : v[4];
			ry = el[0] == 'c' ? v[6] : v[5];
			if (rx <= 0 || ry <= 0)
				return;
			x = v[0] - rx;
			y = v[1] - ry;
			w = rx * 2.0f;
			h = ry * 2.0f;
		}
		if (rx < 1e-5f || ry < 1e-4f) {
			svg_move_to(p, x, y);
			svg_line_to(p, x + w, y);
			svg_line_to(p, x + w, y + h);
			svg_line_to(p, x, y + h);
		}
		else {
			float krx = rx * (1 - SVG_KAPPA90), kry = ry * (1 - SVG_KAPPA90);
			int   hl = fabsf(w - 2 * rx) > 1e-5f, vl = fabsf(h - 2 * ry) > 1e-5f;
			svg_move_to(p, x + w, y + ry);
			if (vl)
				svg_line_to(p, x + w, y + h - ry);
			svg_cubic_to(p, x + w, y + h - kry, x + w - krx, y + h, x + w - rx, y + h);
			if (hl)
				svg_line_to(p, x + rx, y + h);
			svg_cubic_to(p, x + krx, y + h, x, y + h - kry, x, y + h - ry);
			if (vl)
				svg_line_to(p, x, y + ry);
			svg_cubic_to(p, x, y + kry, x + krx, y, x + rx, y);
			if (hl)
				svg_line_to(p, x + w - rx, y);
			svg_cubic_to(p, x + w - krx, y, x + w, y + kry, x + w, y + ry);
		}
		svg_add_path(p, 1);
	}
	else if (el[0] == 'l') { // line
		svg_move_to(p, v[0], v[1]);
		svg_line_to(p, v[2], v[3]);
		svg_add_path(p, 0);
	}
	else if (pts) { // polyline / polygon
		float xy[2];
		for (int n = 0, ni = 0; *pts;) {
			while (*pts && (svg_isspace(*pts) || *pts == ','))
				pts++;
			if (!*pts)
				break;
			xy[ni++] = svg_parse_float(&pts);
			if (ni == 2) {
				if (n++ == 0)
					svg_move_to(p, xy[0], xy[1]);
				else
					svg_line_to(p, xy[0], xy[1]);
				ni = 0;
			}
		}
		svg_add_path(p, el[4] == 'g');
	}
	svg_add_shape(p);
}

static void svg_parse_grad(svg_parser_t *p, const char **attr, uint8_t type) {
	svg_grad_def_t *g = (svg_grad_def_t *)calloc(1, sizeof(svg_grad_def_t));
	if (!g)
		return;
	g->units = 1;
	g->type  = type;
	xf_id(g->xform);
	if (type == SVG_PAINT_LINEAR) {
		g->c[0] = g->c[1] = g->c[3] = (svg_coord_t){0, SVG_U_PCT};
		g->c[2]                     = (svg_coord_t){100, SVG_U_PCT};
	}
	else
		g->c[0] = g->c[1] = g->c[2] = (svg_coord_t){50, SVG_U_PCT};
	for (int i = 0; attr[i]; i += 2) {
		const char *k = attr[i], *v = attr[i + 1];
		if (strcmp(k, "id") == 0)
			strncpy(g->id, v, 63);
		else if (!svg_parse_attr(p, k, v)) {
			if (strcmp(k, "gradientUnits") == 0)
				g->units = strcmp(v, "objectBoundingBox") == 0;
			else if (strcmp(k, "gradientTransform") == 0)
				svg_parse_transform(g->xform, v);
			else if (strcmp(k, "x1") == 0 || strcmp(k, "cx") == 0)
				g->c[0] = svg_parse_coord_raw(v);
			else if (strcmp(k, "y1") == 0 || strcmp(k, "cy") == 0)
				g->c[1] = svg_parse_coord_raw(v);
			else if (strcmp(k, "x2") == 0 || strcmp(k, "r") == 0)
				g->c[2] = svg_parse_coord_raw(v);
			else if (strcmp(k, "y2") == 0)
				g->c[3] = svg_parse_coord_raw(v);
			else if (strcmp(k, "fx") == 0) {
				g->c[3] = svg_parse_coord_raw(v);
				g->has_f |= 1;
			}
			else if (strcmp(k, "fy") == 0) {
				g->c[4] = svg_parse_coord_raw(v);
				g->has_f |= 2;
			}
			else if (strcmp(k, "spreadMethod") == 0)
				g->spread = strcmp(v, "reflect") == 0 ? SVG_SPREAD_REFLECT : (strcmp(v, "repeat") == 0 ? SVG_SPREAD_REPEAT : SVG_SPREAD_PAD);
			else if (strcmp(k, "xlink:href") == 0 || strcmp(k, "href") == 0)
				strncpy(g->ref, *v == '#' ? v + 1 : v, 63);
		}
	}
	g->next  = p->grads;
	p->grads = g;
}

static void svg_push_attr(svg_parser_t *p) {
	if (p->attr_head < SVG_MAX_ATTR - 1) {
		p->attr[p->attr_head + 1] = p->attr[p->attr_head];
		p->attr_head++;
	}
}

static void svg_parse_xml(svg_parser_t *p, char *s) {
	while (*s) {
		while (*s && *s != '<')
			s++;
		if (!*s++)
			break;
		if (strncmp(s, "!--", 3) == 0) {
			char *e = strstr(s + 3, "-->");
			s       = e ? e + 3 : s + strlen(s);
			continue;
		}
		char *tag = s, q = 0;
		while (*s && (q || *s != '>')) {
			if (q)
				q = (*s == q) ? 0 : q;
			else if (*s == '"' || *s == '\'')
				q = *s;
			s++;
		}
		if (*s)
			*s++ = '\0';
		while (*tag && svg_isspace(*tag))
			tag++;
		if (!*tag || *tag == '?' || *tag == '!')
			continue;
		int is_end = (*tag == '/'), is_start = !is_end;
		if (is_end)
			tag++;
		char *el = tag;
		while (*tag && !svg_isspace(*tag) && *tag != '/')
			tag++;
		is_end |= (*tag == '/');
		if (*tag)
			*tag++ = '\0';
		const char *attr[256];
		int         nattr = 0;
		while (!is_end && *tag && nattr < 254) {
			while (*tag && svg_isspace(*tag))
				tag++;
			if (!*tag || *tag == '/') {
				is_end |= (*tag == '/');
				break;
			}
			char *an = tag;
			while (*tag && !svg_isspace(*tag) && *tag != '=')
				tag++;
			if (*tag)
				*tag++ = '\0';
			while (*tag && *tag != '"' && *tag != '\'')
				tag++;
			if (!*tag)
				break;
			char qc = *tag++, *av = tag;
			while (*tag && *tag != qc)
				tag++;
			if (*tag)
				*tag++ = '\0';
			attr[nattr++] = an;
			attr[nattr++] = av;
		}
		attr[nattr] = NULL;
		if (is_start) {
			if (strcmp(el, "defs") == 0)
				p->defs_depth++;
			else if (strcmp(el, "linearGradient") == 0 || strcmp(el, "radialGradient") == 0)
				svg_parse_grad(p, attr, el[0] == 'l' ? SVG_PAINT_LINEAR : SVG_PAINT_RADIAL);
			else if (strcmp(el, "stop") == 0) {
				svg_attr_t *a = &p->attr[p->attr_head];
				a->stop_off   = 0;
				a->stop_col   = 0;
				a->stop_op    = 1;
				for (int i = 0; attr[i]; i += 2)
					svg_parse_attr(p, attr[i], attr[i + 1]);
				svg_grad_def_t *g = p->grads;
				svg_stop_t     *ns;
				if (g && (ns = (svg_stop_t *)realloc(g->stops, (size_t)(g->nstops + 1) * sizeof(svg_stop_t)))) {
					g->stops = ns;
					int idx  = g->nstops++;
					while (idx > 0 && a->stop_off < g->stops[idx - 1].offset) {
						g->stops[idx] = g->stops[idx - 1];
						idx--;
					}
					g->stops[idx] = (svg_stop_t){a->stop_col | ((uint32_t)(a->stop_op * 255.0f) << 24), a->stop_off};
				}
			}
			else if (p->defs_depth == 0) {
				if (strcmp(el, "g") == 0) {
					svg_push_attr(p);
					for (int i = 0; attr[i]; i += 2)
						svg_parse_attr(p, attr[i], attr[i + 1]);
				}
				else if (strcmp(el, "svg") == 0) {
					for (int i = 0; attr[i]; i += 2)
						if (!svg_parse_attr(p, attr[i], attr[i + 1])) {
							if (strcmp(attr[i], "width") == 0)
								p->width = svg_coord(p, attr[i + 1], 0, 0);
							else if (strcmp(attr[i], "height") == 0)
								p->height = svg_coord(p, attr[i + 1], 0, 0);
							else if (strcmp(attr[i], "viewBox") == 0) {
								const char *vs   = attr[i + 1];
								float      *vb[] = {&p->vx, &p->vy, &p->vw, &p->vh};
								for (int k = 0; k < 4; k++) {
									while (*vs && (svg_isspace(*vs) || *vs == '%' || *vs == ','))
										vs++;
									if (!*vs)
										break;
									*vb[k] = svg_parse_float(&vs);
								}
							}
							else if (strcmp(attr[i], "preserveAspectRatio") == 0) {
								const char *v = attr[i + 1];
								if (strstr(v, "none"))
									p->align_type = SVG_ALIGN_NONE;
								else {
									p->align_x    = strstr(v, "xMax") ? 2 : (strstr(v, "xMid") ? 1 : 0);
									p->align_y    = strstr(v, "yMax") ? 2 : (strstr(v, "yMid") ? 1 : 0);
									p->align_type = strstr(v, "slice") ? SVG_ALIGN_SLICE : SVG_ALIGN_MEET;
								}
							}
						}
				}
				else if (strcmp(el, "path") == 0) {
					svg_push_attr(p);
					svg_parse_path(p, attr);
					p->attr_head--;
				}
				else if (strcmp(el, "rect") == 0 || strcmp(el, "circle") == 0 || strcmp(el, "ellipse") == 0 || strcmp(el, "line") == 0 ||
				         strcmp(el, "polyline") == 0 || strcmp(el, "polygon") == 0) {
					svg_push_attr(p);
					svg_parse_shape_el(p, el, attr);
					p->attr_head--;
				}
			}
		}
		if (is_end) {
			if (strcmp(el, "defs") == 0 && p->defs_depth > 0)
				p->defs_depth--;
			else if (strcmp(el, "g") == 0 && p->defs_depth == 0 && p->attr_head > 0)
				p->attr_head--;
		}
	}
}

static void svg_scale_grad(svg_grad_t *g, float tx, float ty, float sx, float sy) {
	float t[6] = {1, 0, 0, 1, tx, ty}, sc[6] = {sx, 0, 0, sy, 0, 0}, tmp[6];
	xf_mul(g->xform, t);
	xf_mul(g->xform, sc);
	memcpy(tmp, g->xform, sizeof(tmp));
	xf_inv(g->xform, tmp);
}

static void svg_scale_viewbox(svg_parser_t *p) {
	if (p->vw == 0) {
		if (p->width > 0)
			p->vw = p->width;
		else if (p->has_ib) {
			p->vx = p->ib[0];
			p->vw = p->ib[2] - p->ib[0];
		}
	}
	if (p->vh == 0) {
		if (p->height > 0)
			p->vh = p->height;
		else if (p->has_ib) {
			p->vy = p->ib[1];
			p->vh = p->ib[3] - p->ib[1];
		}
	}
	if (p->width == 0)
		p->width = p->vw;
	if (p->height == 0)
		p->height = p->vh;
	float tx = -p->vx, ty = -p->vy, sx = p->vw > 0 ? p->width / p->vw : 0, sy = p->vh > 0 ? p->height / p->vh : 0;
	if (p->align_type != SVG_ALIGN_NONE && sx > 0 && sy > 0) {
		sx = sy = (p->align_type == SVG_ALIGN_MEET) ? svg_minf(sx, sy) : svg_maxf(sx, sy);
		tx += (p->width - p->vw * sx) * (p->align_x * 0.5f) / sx;
		ty += (p->height - p->vh * sy) * (p->align_y * 0.5f) / sy;
	}
	float avgs = (sx + sy) * 0.5f;
	for (svg_shape_t *sh = p->shapes; sh; sh = sh->next) {
		for (svg_path_t *pa = sh->paths; pa; pa = pa->next)
			for (int i = 0; i < pa->npts; i++) {
				pa->pts[i * 2]     = (pa->pts[i * 2] + tx) * sx;
				pa->pts[i * 2 + 1] = (pa->pts[i * 2 + 1] + ty) * sy;
			}
		if (sh->fill.grad)
			svg_scale_grad(sh->fill.grad, tx, ty, sx, sy);
		if (sh->stroke.grad)
			svg_scale_grad(sh->stroke.grad, tx, ty, sx, sy);
		sh->stroke_w *= avgs;
		sh->dash_off *= avgs;
		for (int i = 0; i < sh->ndash; i++)
			sh->dashes[i] *= avgs;
	}
}

// Rasterizer geometry
static void rast_add_pt(svg_rast_t *r, float x, float y, uint8_t flags, int dedup) {
	if (dedup && r->npts > 0) {
		svg_pt_t *p  = &r->pts[r->npts - 1];
		float     dx = x - p->x, dy = y - p->y;
		if (dx * dx + dy * dy < 0.0001f) {
			p->flags |= flags;
			return;
		}
	}
	if (r->npts + 1 > r->cpts) {
		r->cpts = r->cpts ? r->cpts * 2 : 64;
		r->pts  = (svg_pt_t *)realloc(r->pts, (size_t)r->cpts * sizeof(svg_pt_t));
		if (!r->pts)
			return;
	}
	r->pts[r->npts++] = (svg_pt_t){x, y, 0, 0, 0, 0, flags};
}

static void rast_add_edge(svg_rast_t *r, float x0, float y0, float x1, float y1) {
	if (y0 == y1)
		return;
	if (r->nedges + 1 > r->cedges) {
		r->cedges = r->cedges ? r->cedges * 2 : 128;
		r->edges  = (svg_edge_t *)realloc(r->edges, (size_t)r->cedges * sizeof(svg_edge_t));
		if (!r->edges)
			return;
	}
	r->edges[r->nedges++] = y0 < y1 ? (svg_edge_t){x0, y0, x1, y1, 1} : (svg_edge_t){x1, y1, x0, y0, -1};
}

static void rast_flatten_cubic(svg_rast_t *r, float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, int lvl, uint8_t flags) {
	if (lvl > 10)
		return;
	float dx = x4 - x1, dy = y4 - y1, d2 = fabsf((x2 - x4) * dy - (y2 - y4) * dx), d3 = fabsf((x3 - x4) * dy - (y3 - y4) * dx);
	if ((d2 + d3) * (d2 + d3) < 0.25f * (dx * dx + dy * dy)) {
		rast_add_pt(r, x4, y4, flags, 1);
		return;
	}
	float x12 = (x1 + x2) * 0.5f, y12 = (y1 + y2) * 0.5f, x23 = (x2 + x3) * 0.5f, y23 = (y2 + y3) * 0.5f, x34 = (x3 + x4) * 0.5f, y34 = (y3 + y4) * 0.5f;
	float x123 = (x12 + x23) * 0.5f, y123 = (y12 + y23) * 0.5f, x234 = (x23 + x34) * 0.5f, y234 = (y23 + y34) * 0.5f;
	float x1234 = (x123 + x234) * 0.5f, y1234 = (y123 + y234) * 0.5f;
	rast_flatten_cubic(r, x1, y1, x12, y12, x123, y123, x1234, y1234, lvl + 1, 0);
	rast_flatten_cubic(r, x1234, y1234, x234, y234, x34, y34, x4, y4, lvl + 1, flags);
}

static float rast_norm(float *x, float *y) {
	float d = sqrtf(*x * *x + *y * *y);
	if (d > 1e-6f) {
		*x /= d;
		*y /= d;
	}
	return d;
}

static void rast_cap(svg_rast_t *r, float *lx, float *ly, float *rx, float *ry, svg_pt_t *p, float dx, float dy, float w, int cap, int ncap, int conn) {
	float dlx = dy, dly = -dx, px = p->x, py = p->y, nx0 = 0, ny0 = 0, nx1 = 0, ny1 = 0;
	if (cap == SVG_CAP_ROUND) {
		float da = SVG_PI / (float)(ncap - 1), dc = cosf(da), ds = sinf(da), ca = w, sa = 0, prvx = 0, prvy = 0;
		for (int i = 0; i < ncap; i++) {
			float x = px - dlx * ca - dx * sa, y = py - dly * ca - dy * sa;
			if (i > 0)
				rast_add_edge(r, prvx, prvy, x, y);
			else {
				nx0 = x;
				ny0 = y;
			}
			prvx    = x;
			prvy    = y;
			float t = ca * dc - sa * ds;
			sa      = ca * ds + sa * dc;
			ca      = t;
		}
		nx1 = prvx;
		ny1 = prvy;
	}
	else {
		if (cap == SVG_CAP_SQUARE) {
			px -= dx * w;
			py -= dy * w;
		}
		nx0 = px - dlx * w;
		ny0 = py - dly * w;
		nx1 = px + dlx * w;
		ny1 = py + dly * w;
		rast_add_edge(r, nx0, ny0, nx1, ny1);
	}
	if (conn) {
		rast_add_edge(r, *lx, *ly, nx0, ny0);
		rast_add_edge(r, nx1, ny1, *rx, *ry);
	}
	*lx = nx0;
	*ly = ny0;
	*rx = nx1;
	*ry = ny1;
}

static void rast_join_side(svg_rast_t *r, float *sx, float *sy, svg_pt_t *p0, svg_pt_t *p1, float w, float sgn, int bevel) {
	float x1, y1;
	if (bevel) {
		float x0 = p1->x + sgn * p0->dy * w, y0 = p1->y - sgn * p0->dx * w;
		x1 = p1->x + sgn * p1->dy * w;
		y1 = p1->y - sgn * p1->dx * w;
		if (sgn < 0) {
			rast_add_edge(r, x0, y0, *sx, *sy);
			rast_add_edge(r, x1, y1, x0, y0);
		}
		else {
			rast_add_edge(r, *sx, *sy, x0, y0);
			rast_add_edge(r, x0, y0, x1, y1);
		}
	}
	else {
		x1 = p1->x + sgn * p1->dmx * w;
		y1 = p1->y + sgn * p1->dmy * w;
		if (sgn < 0)
			rast_add_edge(r, x1, y1, *sx, *sy);
		else
			rast_add_edge(r, *sx, *sy, x1, y1);
	}
	*sx = x1;
	*sy = y1;
}

static void rast_expand_stroke(svg_rast_t *r, int closed, int join, int cap, float lw, float miter) {
	if (r->npts < 2)
		return;
	svg_pt_t *pts = r->pts;
	int       n   = r->npts;
	for (int i = 0, j = n - 1; i < n; j = i++) {
		pts[j].dx = pts[i].x - pts[j].x;
		pts[j].dy = pts[i].y - pts[j].y;
		rast_norm(&pts[j].dx, &pts[j].dy);
	}
	for (int i = 0, j = n - 1; i < n; j = i++) {
		float dmx = (pts[j].dy + pts[i].dy) * 0.5f, dmy = (-pts[j].dx - pts[i].dx) * 0.5f, r2 = dmx * dmx + dmy * dmy;
		if (r2 > 1e-6f) {
			float s2 = 1.0f / r2 > 600.0f ? 600.0f : 1.0f / r2;
			dmx *= s2;
			dmy *= s2;
		}
		pts[i].dmx   = dmx;
		pts[i].dmy   = dmy;
		pts[i].flags = pts[i].flags & SVG_PT_CORNER;
		if (pts[i].dx * pts[j].dy - pts[j].dx * pts[i].dy > 0)
			pts[i].flags |= SVG_PT_LEFT;
		if ((pts[i].flags & SVG_PT_CORNER) && (r2 * miter * miter < 1.0f || join != SVG_JOIN_MITER))
			pts[i].flags |= SVG_PT_BEVEL;
	}
	float w = lw * 0.5f, da_c = acosf(w / (w + 0.25f)) * 2.0f;
	int   ncap = da_c > 1e-5f ? (int)ceilf(SVG_PI / da_c) : 2;
	if (ncap < 2)
		ncap = 2;
	float     lx = 0, ly = 0, rx = 0, ry = 0, flx = 0, fly = 0, frx = 0, fry = 0;
	svg_pt_t *p0 = closed ? &pts[n - 1] : &pts[0], *p1 = closed ? &pts[0] : &pts[1];
	int       s = closed ? 0 : 1, e = closed ? n : n - 1;
	if (closed) {
		float dx = p1->x - p0->x, dy = p1->y - p0->y, len = rast_norm(&dx, &dy);
		float mx = p0->x + dx * len * 0.5f, my = p0->y + dy * len * 0.5f;
		flx = lx = mx - dy * w;
		fly = ly = my + dx * w;
		frx = rx = mx + dy * w;
		fry = ry = my - dx * w;
	}
	else {
		float dx = p1->x - p0->x, dy = p1->y - p0->y;
		rast_norm(&dx, &dy);
		rast_cap(r, &lx, &ly, &rx, &ry, p0, dx, dy, w, cap, ncap, 0);
	}
	for (int j = s; j < e; j++, p0 = p1++) {
		if ((p1->flags & SVG_PT_CORNER) && join == SVG_JOIN_ROUND) {
			float a0 = atan2f(-p0->dx, p0->dy), a1 = atan2f(-p1->dx, p1->dy), da = a1 - a0;
			da += da < -SVG_PI ? 2 * SVG_PI : (da > SVG_PI ? -2 * SVG_PI : 0);
			int cnt   = (int)ceilf((fabsf(da) / SVG_PI) * (float)ncap);
			cnt       = cnt < 2 ? 2 : (cnt > ncap ? ncap : cnt);
			float stp = da / (float)(cnt - 1), dc = cosf(stp), ds = sinf(stp), ca = cosf(a0) * w, sa = sinf(a0) * w;
			for (int i = 0; i < cnt; i++) {
				float lx1 = p1->x - ca, ly1 = p1->y - sa, rx1 = p1->x + ca, ry1 = p1->y + sa;
				rast_add_edge(r, lx1, ly1, lx, ly);
				rast_add_edge(r, rx, ry, rx1, ry1);
				lx      = lx1;
				ly      = ly1;
				rx      = rx1;
				ry      = ry1;
				float t = ca * dc - sa * ds;
				sa      = ca * ds + sa * dc;
				ca      = t;
			}
		}
		else {
			int corner = p1->flags & SVG_PT_CORNER;
			rast_join_side(r, &lx, &ly, p0, p1, w, -1.0f, corner && ((p1->flags & SVG_PT_BEVEL) || !(p1->flags & SVG_PT_LEFT)));
			rast_join_side(r, &rx, &ry, p0, p1, w, 1.0f, corner && ((p1->flags & SVG_PT_BEVEL) || (p1->flags & SVG_PT_LEFT)));
		}
	}
	if (closed) {
		rast_add_edge(r, flx, fly, lx, ly);
		rast_add_edge(r, rx, ry, frx, fry);
	}
	else {
		float dx = p1->x - p0->x, dy = p1->y - p0->y;
		rast_norm(&dx, &dy);
		rast_cap(r, &rx, &ry, &lx, &ly, p1, -dx, -dy, w, cap, ncap, 1);
	}
}

static void rast_flatten_stroke(svg_rast_t *r, svg_shape_t *sh) {
	for (svg_path_t *pa = sh->paths; pa; pa = pa->next) {
		r->npts = 0;
		rast_add_pt(r, pa->pts[0], pa->pts[1], SVG_PT_CORNER, 1);
		for (int i = 0; i < pa->npts - 1; i += 3) {
			float *c = &pa->pts[i * 2];
			rast_flatten_cubic(r, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], 0, SVG_PT_CORNER);
		}
		if (r->npts < 2)
			continue;
		int   closed = pa->closed;
		float dx0 = r->pts[0].x - r->pts[r->npts - 1].x, dy0 = r->pts[0].y - r->pts[r->npts - 1].y;
		if (dx0 * dx0 + dy0 * dy0 < 0.0001f) {
			r->npts--;
			closed = 1;
		}
		if (sh->ndash == 0) {
			rast_expand_stroke(r, closed, sh->join, sh->cap, sh->stroke_w, sh->miter);
			continue;
		}
		if (closed)
			rast_add_pt(r, r->pts[0].x, r->pts[0].y, r->pts[0].flags, 0);
		if (r->npts > r->cpts2) {
			r->cpts2 = r->npts;
			r->pts2  = (svg_pt_t *)realloc(r->pts2, (size_t)r->cpts2 * sizeof(svg_pt_t));
			if (!r->pts2)
				return;
		}
		memcpy(r->pts2, r->pts, (size_t)r->npts * sizeof(svg_pt_t));
		r->npts2  = r->npts;
		float tot = 0;
		for (int j = 0; j < sh->ndash; j++)
			tot += sh->dashes[j];
		if (sh->ndash & 1)
			tot *= 2.0f;
		float off = fmodf(sh->dash_off, tot);
		if (off < 0)
			off += tot;
		int idash = 0, on = 1;
		while (off > sh->dashes[idash]) {
			off -= sh->dashes[idash];
			idash = (idash + 1) % sh->ndash;
			on    = !on;
		}
		float    dlen = sh->dashes[idash] - off, tdist = 0;
		svg_pt_t cur = r->pts2[0];
		r->npts      = 0;
		rast_add_pt(r, cur.x, cur.y, cur.flags, 0);
		for (int j = 1; j < r->npts2;) {
			float dx = r->pts2[j].x - cur.x, dy = r->pts2[j].y - cur.y, dist = sqrtf(dx * dx + dy * dy);
			if (tdist + dist > dlen) {
				float t = dist > 1e-6f ? (dlen - tdist) / dist : 0, x = cur.x + dx * t, y = cur.y + dy * t;
				rast_add_pt(r, x, y, SVG_PT_CORNER, 1);
				if (r->npts > 1 && on)
					rast_expand_stroke(r, 0, sh->join, sh->cap, sh->stroke_w, sh->miter);
				on      = !on;
				idash   = (idash + 1) % sh->ndash;
				dlen    = sh->dashes[idash];
				cur     = (svg_pt_t){x, y, 0, 0, 0, 0, SVG_PT_CORNER};
				tdist   = 0;
				r->npts = 0;
				rast_add_pt(r, cur.x, cur.y, cur.flags, 0);
			}
			else {
				tdist += dist;
				cur = r->pts2[j++];
				rast_add_pt(r, cur.x, cur.y, cur.flags, 0);
			}
		}
		if (r->npts > 1 && on)
			rast_expand_stroke(r, 0, sh->join, sh->cap, sh->stroke_w, sh->miter);
	}
}

// Premultiplied paint LUT & analytic scanline rasterizer
static uint32_t svg_premul(uint32_t c, float op) {
	int a = ((int)(c >> 24) * (int)(svg_clampf(op, 0, 1) * 256.0f)) >> 8;
	return (uint32_t)svg_div255((int)(c & 255) * a) | ((uint32_t)svg_div255((int)((c >> 8) & 255) * a) << 8) |
	       ((uint32_t)svg_div255((int)((c >> 16) & 255) * a) << 16) | ((uint32_t)a << 24);
}

static inline int svg_spread_idx(float t, uint8_t spread) {
	if (spread == SVG_SPREAD_PAD)
		return t <= 0.0f ? 0 : (t >= 1.0f ? 255 : (int)(t * 255.0f));
	if (spread == SVG_SPREAD_REPEAT)
		t -= floorf(t);
	else {
		t     = fabsf(t);
		int n = (int)t;
		t -= (float)n;
		if (n & 1)
			t = 1.0f - t;
	}
	int idx = (int)(t * 255.0f);
	return idx < 0 ? 0 : (idx > 255 ? 255 : idx);
}

static inline void svg_blend(uint8_t *dst, uint32_t c, int cov) {
	int ca = (int)(c >> 24), cr = (int)(c & 255), cg = (int)((c >> 8) & 255), cb = (int)((c >> 16) & 255);
	if (cov == 255) {
		if (ca == 255) {
			dst[0] = (uint8_t)cr;
			dst[1] = (uint8_t)cg;
			dst[2] = (uint8_t)cb;
			dst[3] = 255;
			return;
		}
		if (ca == 0)
			return;
		int ia = 255 - ca;
		dst[0] = (uint8_t)(cr + svg_div255(ia * dst[0]));
		dst[1] = (uint8_t)(cg + svg_div255(ia * dst[1]));
		dst[2] = (uint8_t)(cb + svg_div255(ia * dst[2]));
		dst[3] = (uint8_t)(ca + svg_div255(ia * dst[3]));
		return;
	}
	int a = svg_div255(ca * cov);
	if (a == 0)
		return;
	int ia = 255 - a;
	dst[0] = (uint8_t)(svg_div255(cr * cov) + svg_div255(ia * dst[0]));
	dst[1] = (uint8_t)(svg_div255(cg * cov) + svg_div255(ia * dst[1]));
	dst[2] = (uint8_t)(svg_div255(cb * cov) + svg_div255(ia * dst[2]));
	dst[3] = (uint8_t)(a + svg_div255(ia * dst[3]));
}

static inline int svg_cov(float acc, uint8_t fill_rule) {
	float cv = fabsf(acc);
	if (cv < 1e-4f)
		return 0;
	if (fill_rule == SVG_FILL_NONZERO)
		return cv >= 0.998f ? 255 : (int)(cv * 255.0f + 0.5f);
	int n = (int)cv;
	cv -= (float)n;
	if (n & 1)
		cv = 1.0f - cv;
	return (int)(cv * 255.0f + 0.5f);
}

static void rast_render_edges(svg_rast_t *r, svg_paint_t *paint, float opacity, uint8_t fill_rule) {
	if (r->nedges == 0)
		return;
	float fx0 = r->edges[0].x0, fy0 = r->edges[0].y0, fx1 = fx0, fy1 = r->edges[0].y1;
	for (int i = 0; i < r->nedges; i++) {
		svg_edge_t *e = &r->edges[i];
		fx0           = svg_minf(fx0, svg_minf(e->x0, e->x1));
		fx1           = svg_maxf(fx1, svg_maxf(e->x0, e->x1));
		fy0           = svg_minf(fy0, e->y0);
		fy1           = svg_maxf(fy1, e->y1);
	}
	int xmin = (int)floorf(fx0), xmax = (int)ceilf(fx1), ymin = (int)floorf(fy0), ymax = (int)ceilf(fy1);
	xmin   = xmin < 0 ? 0 : xmin;
	xmax   = xmax > r->w ? r->w : xmax;
	ymin   = ymin < 0 ? 0 : ymin;
	ymax   = ymax > r->h ? r->h : ymax;
	int bw = xmax - xmin, bh = ymax - ymin;
	if (bw <= 0 || bh <= 0)
		return;

	uint32_t    lut[256], solid_c = 0;
	svg_grad_t *grad = paint->grad;
	if (paint->type == SVG_PAINT_COLOR) {
		solid_c = svg_premul(paint->color, opacity);
		if ((solid_c >> 24) == 0)
			return;
	}
	else if (grad) {
		if (grad->nstops == 0)
			memset(lut, 0, sizeof(lut));
		else {
			int ia = (int)(svg_clampf(grad->stops[0].offset, 0, 1) * 255.0f);
			int ib = (int)(svg_clampf(grad->stops[grad->nstops - 1].offset, 0, 1) * 255.0f);
			for (int i = 0; i < ia; i++)
				lut[i] = grad->stops[0].color;
			for (int i = 0; i < grad->nstops - 1; i++) {
				int sa = (int)(svg_clampf(grad->stops[i].offset, 0, 1) * 255.0f), sb = (int)(svg_clampf(grad->stops[i + 1].offset, 0, 1) * 255.0f);
				if (sb <= sa)
					continue;
				uint32_t c0 = grad->stops[i].color, c1 = grad->stops[i + 1].color;
				for (int j = 0, cnt = sb - sa; j < cnt; j++) {
					int      iu = (j * 256) / cnt, inv = 256 - iu;
					uint32_t c = 0;
					for (int ch = 0; ch < 32; ch += 8)
						c |= (uint32_t)((((int)((c0 >> ch) & 255) * inv + (int)((c1 >> ch) & 255) * iu) >> 8)) << ch;
					lut[sa + j] = c;
				}
			}
			for (int i = ib; i < 256; i++)
				lut[i] = grad->stops[grad->nstops - 1].color;
			for (int i = 0; i < 256; i++)
				lut[i] = svg_premul(lut[i], opacity);
		}
	}
	else
		return;

	int sw = bw + 1, band_h = 65536 / sw;
	band_h = band_h < 1 ? 1 : (band_h > bh ? bh : band_h);
	if (sw * band_h > r->caccum) {
		r->caccum = sw * band_h;
		r->accum  = (float *)realloc(r->accum, (size_t)r->caccum * sizeof(float));
		if (!r->accum)
			return;
	}

	float  *gt = grad ? grad->xform : NULL, dr2 = grad ? 1.0f - (grad->fx * grad->fx + grad->fy * grad->fy) : 0;
	uint8_t spread = grad ? grad->spread : 0;
	int     has_f  = grad && (grad->fx != 0 || grad->fy != 0);

	for (int by0 = ymin; by0 < ymax; by0 += band_h) {
		int by1 = by0 + band_h > ymax ? ymax : by0 + band_h;
		memset(r->accum, 0, (size_t)(sw * (by1 - by0)) * sizeof(float));
		for (int i = 0; i < r->nedges; i++) {
			svg_edge_t *e = &r->edges[i];
			if (e->y1 <= (float)by0 || e->y0 >= (float)by1)
				continue;
			float dxdy = (e->x1 - e->x0) / (e->y1 - e->y0);
			float cy = e->y0 < (float)by0 ? (float)by0 : e->y0, cx = e->x0 + (cy - e->y0) * dxdy;
			float ey = e->y1 > (float)by1 ? (float)by1 : e->y1, fdir = (float)e->dir;
			while (cy < ey) {
				int    iy = (int)cy;
				float  ny = (float)(iy + 1) > ey ? ey : (float)(iy + 1), dy = ny - cy, nx = cx + dy * dxdy, w = dy * fdir;
				float *row = r->accum + (iy - by0) * sw, lx = cx - (float)xmin, rx = nx - (float)xmin;
				if (lx > rx) {
					float t = lx;
					lx      = rx;
					rx      = t;
				}
				if (rx <= 0)
					row[0] += w;
				else if (lx < (float)bw) {
					if (lx < 0) {
						float wl = w * (-lx / (rx - lx));
						row[0] += wl;
						w -= wl;
						lx = 0;
					}
					if (rx > (float)bw) {
						w *= ((float)bw - lx) / (rx - lx);
						rx = (float)bw;
					}
					if (rx - lx < 1e-6f) {
						int ix = (int)lx;
						if (ix < bw) {
							float mid = lx - (float)ix;
							row[ix] += w * (1.0f - mid);
							row[ix + 1] += w * mid;
						}
					}
					else {
						float inv = w / (rx - lx), x = lx;
						for (int ix = (int)lx; ix < bw; ix++) {
							float nxc = (float)(ix + 1) > rx ? rx : (float)(ix + 1), s = (nxc - x) * inv, mid = 0.5f * (x + nxc) - (float)ix;
							row[ix] += s * (1.0f - mid);
							row[ix + 1] += s * mid;
							if ((x = nxc) >= rx)
								break;
						}
					}
				}
				cy = ny;
				cx = nx;
			}
		}

		for (int y = by0; y < by1; y++) {
			float   *row = r->accum + (y - by0) * sw, acc = 0;
			uint8_t *dst = r->dst + ((size_t)y * (size_t)r->w + (size_t)xmin) * 4;
			if (paint->type == SVG_PAINT_COLOR) {
				for (int x = 0; x < bw; x++, dst += 4) {
					acc += row[x];
					int ic = svg_cov(acc, fill_rule);
					if (ic > 0)
						svg_blend(dst, solid_c, ic);
				}
			}
			else {
				float gx = (float)xmin * gt[0] + (float)y * gt[2] + gt[4], gy = (float)xmin * gt[1] + (float)y * gt[3] + gt[5];
				for (int x = 0; x < bw; x++, dst += 4, gx += gt[0], gy += gt[1]) {
					acc += row[x];
					int ic = svg_cov(acc, fill_rule);
					if (ic == 0)
						continue;
					float t = gy;
					if (paint->type == SVG_PAINT_RADIAL) {
						if (!has_f) {
							float d2 = gx * gx + gy * gy;
							t        = (spread == SVG_SPREAD_PAD && d2 >= 1.0f) ? 1.0f : sqrtf(d2);
						}
						else {
							float ddx = gx - grad->fx, ddy = gy - grad->fy, d = ddx * ddx + ddy * ddy, b = ddx * grad->fx + ddy * grad->fy;
							t = d < 1e-12f ? 0 : d / (sqrtf(b * b + d * dr2) - b);
						}
					}
					svg_blend(dst, lut[svg_spread_idx(t, spread)], ic);
				}
			}
		}
	}
}

static void svg_unpremul_defringe(uint8_t *img, int w, int h) {
	int stride = w * 4;
	for (int y = 0; y < h; y++) {
		uint8_t *p = img + (size_t)y * (size_t)stride;
		for (int x = 0; x < w; x++, p += 4) {
			uint32_t a = p[3];
			if (a != 0 && a != 255) {
				uint32_t inv = (255u << 16) / a;
				for (int k = 0; k < 3; k++) {
					uint32_t v = ((uint32_t)p[k] * inv + 0x8000u) >> 16;
					p[k]       = (uint8_t)(v > 255 ? 255 : v);
				}
			}
		}
	}
	for (int y = 0; y < h; y++) {
		uint8_t *p = img + (size_t)y * (size_t)stride;
		for (int x = 0; x < w; x++, p += 4) {
			if (p[3] || (x > 0 && x + 1 < w && y > 0 && y + 1 < h && !(p[-1] | p[7] | p[-stride + 3] | p[stride + 3])))
				continue;
			int r = 0, g = 0, b = 0, n = 0, off[4] = {-4, 4, -stride, stride}, ok[4] = {x > 0, x + 1 < w, y > 0, y + 1 < h};
			for (int k = 0; k < 4; k++)
				if (ok[k] && p[off[k] + 3]) {
					r += p[off[k]];
					g += p[off[k] + 1];
					b += p[off[k] + 2];
					n++;
				}
			if (n) {
				p[0] = (uint8_t)(r / n);
				p[1] = (uint8_t)(g / n);
				p[2] = (uint8_t)(b / n);
			}
		}
	}
}

static void svg_free_parser(svg_parser_t *p) {
	for (svg_path_t *pa = p->plist, *nx; pa; pa = nx) {
		nx = pa->next;
		free(pa->pts);
		free(pa);
	}
	for (svg_grad_def_t *g = p->grads, *nx; g; g = nx) {
		nx = g->next;
		free(g->stops);
		free(g);
	}
	for (svg_shape_t *sh = p->shapes, *nx; sh; sh = nx) {
		nx = sh->next;
		for (svg_path_t *pa = sh->paths, *pn; pa; pa = pn) {
			pn = pa->next;
			free(pa->pts);
			free(pa);
		}
		free(sh->fill.grad);
		free(sh->stroke.grad);
		free(sh);
	}
	free(p->pts);
	free(p);
}

void *io_svg_parse(char *buf) {
	svg_parser_t *p;
	if (!buf || !(p = (svg_parser_t *)calloc(1, sizeof(svg_parser_t))))
		return NULL;
	xf_id(p->attr[0].xform);
	p->attr[0].opacity = p->attr[0].fill_op = p->attr[0].stroke_op = p->attr[0].stop_op = p->attr[0].stroke_w = 1.0f;
	p->attr[0].miter                                                                                          = 4.0f;
	p->attr[0].has_fill = p->attr[0].visible = 1;

	svg_parse_xml(p, buf);
	svg_scale_viewbox(p);

	int      w = (int)p->width, h = (int)p->height;
	uint8_t *pixels = (w > 0 && h > 0) ? (uint8_t *)calloc((size_t)w * (size_t)h, 4) : NULL;
	if (!pixels) {
		svg_free_parser(p);
		return NULL;
	}

	svg_rast_t r = {0};
	r.dst        = pixels;
	r.w          = w;
	r.h          = h;

	for (svg_shape_t *sh = p->shapes; sh; sh = sh->next) {
		if (!sh->visible)
			continue;
		if (sh->fill.type != SVG_PAINT_NONE) {
			r.nedges = 0;
			for (svg_path_t *pa = sh->paths; pa; pa = pa->next) {
				r.npts = 0;
				rast_add_pt(&r, pa->pts[0], pa->pts[1], 0, 1);
				for (int i = 0; i < pa->npts - 1; i += 3) {
					float *c = &pa->pts[i * 2];
					rast_flatten_cubic(&r, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], 0, 0);
				}
				rast_add_pt(&r, pa->pts[0], pa->pts[1], 0, 1);
				for (int i = 0, j = r.npts - 1; i < r.npts; j = i++)
					rast_add_edge(&r, r.pts[j].x, r.pts[j].y, r.pts[i].x, r.pts[i].y);
			}
			rast_render_edges(&r, &sh->fill, sh->opacity, sh->fill_rule);
		}
		if (sh->stroke.type != SVG_PAINT_NONE && sh->stroke_w > 0.01f) {
			r.nedges = 0;
			rast_flatten_stroke(&r, sh);
			rast_render_edges(&r, &sh->stroke, sh->opacity, SVG_FILL_NONZERO);
		}
	}

	svg_unpremul_defringe(pixels, w, h);
	free(r.edges);
	free(r.pts);
	free(r.pts2);
	free(r.accum);
	svg_free_parser(p);

	buffer_t *b = (buffer_t *)malloc(sizeof(buffer_t));
	b->buffer   = pixels;
	b->length = b->capacity = (uint32_t)((size_t)w * (size_t)h * 4);
	return gpu_create_texture_from_bytes(b, w, h, 0);
}
