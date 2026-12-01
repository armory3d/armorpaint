#ifndef IRON_TTF_H
#define IRON_TTF_H

#include <stdint.h>

enum {
	IRON_TTF_VMOVE = 1,
	IRON_TTF_VLINE,
	IRON_TTF_VCURVE,
	IRON_TTF_VCUBIC
};

typedef struct {
	int16_t x, y, cx, cy, cx1, cy1;
	uint8_t type;
} iron_ttf_vertex_t;

typedef struct {
	int      w, h, stride;
	uint8_t *pixels;
} iron_ttf_bitmap_t;

typedef struct {
	const uint8_t *p;
	int            size;
} iron_ttf_buf_t;

typedef struct {
	const uint8_t *data;
	int            fontstart;
	int            num_glyphs;
	int            loca, head, glyf, hhea, hmtx, kern, gpos;
	int            index_map;
	int            index_to_loc_format;
	iron_ttf_buf_t cff, charstrings, gsubrs, subrs, fontdicts, fdselect;
} iron_ttf_t;

int   iron_ttf_get_number_of_fonts(const uint8_t *data);
int   iron_ttf_get_font_offset(const uint8_t *data, int index);
int   iron_ttf_init(iron_ttf_t *info, const uint8_t *data, int offset);
float iron_ttf_scale_for_pixel_height(const iron_ttf_t *info, float pixels);
void  iron_ttf_get_vmetrics(const iron_ttf_t *info, int *ascent, int *descent, int *line_gap);
int   iron_ttf_find_glyph(const iron_ttf_t *info, int codepoint);
void  iron_ttf_get_hmetrics(const iron_ttf_t *info, int glyph, int *advance, int *lsb);
int   iron_ttf_get_kern_advance(const iron_ttf_t *info, int glyph1, int glyph2);
int   iron_ttf_get_glyph_box(const iron_ttf_t *info, int glyph, int *x0, int *y0, int *x1, int *y1);
int   iron_ttf_get_glyph_shape(const iron_ttf_t *info, int glyph, iron_ttf_vertex_t **verts);
void  iron_ttf_free_shape(iron_ttf_vertex_t *verts);
void  iron_ttf_rasterize(iron_ttf_bitmap_t *bm, float flatness, const iron_ttf_vertex_t *verts, int num_verts, float scale_x, float scale_y, float shift_x,
                         float shift_y, int x_off, int y_off, int invert);

#endif

#ifndef IRON_TTF_HEADER_ONLY

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TTF_TAG(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static inline uint16_t ttf_u16(const uint8_t *p) {
	return (uint16_t)(((uint32_t)p[0] << 8) | p[1]);
}

static inline int16_t ttf_i16(const uint8_t *p) {
	return (int16_t)ttf_u16(p);
}

static inline uint32_t ttf_u32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int ttf_is_font(const uint8_t *d) {
	uint32_t tag = ttf_u32(d);
	return tag == 0x00010000u || tag == TTF_TAG('O', 'T', 'T', 'O') || tag == TTF_TAG('t', 'r', 'u', 'e') || tag == TTF_TAG('t', 'y', 'p', '1') ||
	       tag == TTF_TAG('1', 0, 0, 0);
}

static int ttf_is_ttc(const uint8_t *d) {
	if (ttf_u32(d) != TTF_TAG('t', 't', 'c', 'f')) {
		return 0;
	}
	uint32_t ver = ttf_u32(d + 4);
	return ver == 0x00010000u || ver == 0x00020000u;
}

int iron_ttf_get_number_of_fonts(const uint8_t *data) {
	if (ttf_is_font(data)) {
		return 1;
	}
	if (ttf_is_ttc(data)) {
		return (int)ttf_u32(data + 8);
	}
	return -1;
}

int iron_ttf_get_font_offset(const uint8_t *data, int index) {
	if (ttf_is_font(data)) {
		return index == 0 ? 0 : -1;
	}
	if (ttf_is_ttc(data)) {
		int n = (int)ttf_u32(data + 8);
		if (index >= 0 && index < n) {
			return (int)ttf_u32(data + 12 + index * 4);
		}
	}
	return -1;
}

static uint32_t ttf_find_table(const uint8_t *data, int fontstart, uint32_t tag, uint32_t *out_len) {
	int num_tables = ttf_u16(data + fontstart + 4);
	int dir        = fontstart + 12;
	for (int i = 0; i < num_tables; ++i) {
		const uint8_t *e = data + dir + i * 16;
		if (ttf_u32(e) == tag) {
			if (out_len) {
				*out_len = ttf_u32(e + 12);
			}
			return ttf_u32(e + 8);
		}
	}
	if (out_len) {
		*out_len = 0;
	}
	return 0;
}

// --- CFF helpers ---

static iron_ttf_buf_t cff_slice(iron_ttf_buf_t b, int off, int len) {
	if (off < 0 || len < 0 || off > b.size || len > b.size - off) {
		return (iron_ttf_buf_t){NULL, 0};
	}
	return (iron_ttf_buf_t){b.p + off, len};
}

static uint32_t cff_read_off(const uint8_t *p, int n) {
	uint32_t v = 0;
	for (int i = 0; i < n; ++i) {
		v = (v << 8) | p[i];
	}
	return v;
}

static iron_ttf_buf_t cff_read_index(iron_ttf_buf_t b, int *pos) {
	int start = *pos;
	if (start + 2 > b.size) {
		*pos = b.size;
		return (iron_ttf_buf_t){NULL, 0};
	}
	int count = ttf_u16(b.p + start);
	if (count == 0) {
		*pos = start + 2;
		return cff_slice(b, start, 2);
	}
	if (start + 3 > b.size) {
		*pos = b.size;
		return (iron_ttf_buf_t){NULL, 0};
	}
	int off_size = b.p[start + 2];
	if (off_size < 1 || off_size > 4) {
		*pos = b.size;
		return (iron_ttf_buf_t){NULL, 0};
	}
	int off_end = start + 3 + (count + 1) * off_size;
	if (off_end > b.size) {
		*pos = b.size;
		return (iron_ttf_buf_t){NULL, 0};
	}
	uint32_t last_off = cff_read_off(b.p + start + 3 + count * off_size, off_size);
	int      end      = off_end + (int)last_off - 1;
	if (end < off_end || end > b.size) {
		*pos = b.size;
		return (iron_ttf_buf_t){NULL, 0};
	}
	*pos = end;
	return cff_slice(b, start, end - start);
}

static int cff_index_count(iron_ttf_buf_t idx) {
	return idx.size >= 2 ? ttf_u16(idx.p) : 0;
}

static iron_ttf_buf_t cff_index_get(iron_ttf_buf_t idx, int i) {
	if (idx.size < 3) {
		return (iron_ttf_buf_t){NULL, 0};
	}
	int count = ttf_u16(idx.p);
	if (i < 0 || i >= count) {
		return (iron_ttf_buf_t){NULL, 0};
	}
	int      off_size  = idx.p[2];
	int      data_base = 3 + (count + 1) * off_size - 1;
	uint32_t o0        = cff_read_off(idx.p + 3 + i * off_size, off_size);
	uint32_t o1        = cff_read_off(idx.p + 3 + (i + 1) * off_size, off_size);
	if (o1 < o0) {
		return (iron_ttf_buf_t){NULL, 0};
	}
	return cff_slice(idx, data_base + (int)o0, (int)(o1 - o0));
}

static int cff_decode_int(const uint8_t *p, int size, int *pos, int *out) {
	if (*pos >= size) {
		return 0;
	}
	int b0 = p[(*pos)++];
	if (b0 >= 32 && b0 <= 246) {
		*out = b0 - 139;
		return 1;
	}
	if (b0 >= 247 && b0 <= 250 && *pos < size) {
		*out = (b0 - 247) * 256 + p[(*pos)++] + 108;
		return 1;
	}
	if (b0 >= 251 && b0 <= 254 && *pos < size) {
		*out = -(b0 - 251) * 256 - p[(*pos)++] - 108;
		return 1;
	}
	if (b0 == 28 && *pos + 2 <= size) {
		*out = ttf_i16(p + *pos);
		*pos += 2;
		return 1;
	}
	if (b0 == 29 && *pos + 4 <= size) {
		*out = (int)ttf_u32(p + *pos);
		*pos += 4;
		return 1;
	}
	return 0;
}

static int cff_dict_get_ints(iron_ttf_buf_t dict, int key, int count, int *out) {
	int args[48];
	int n   = 0;
	int pos = 0;
	while (pos < dict.size) {
		uint8_t b0 = dict.p[pos];
		if (b0 <= 21) {
			pos++;
			int op = b0;
			if (b0 == 12) {
				if (pos >= dict.size) {
					return 0;
				}
				op = 0x100 | dict.p[pos++];
			}
			if (op == key) {
				if (n < count) {
					return 0;
				}
				for (int i = 0; i < count; ++i) {
					out[i] = args[i];
				}
				return 1;
			}
			n = 0;
		}
		else if (b0 == 30) {
			pos++;
			while (pos < dict.size) {
				uint8_t nib = dict.p[pos++];
				if ((nib >> 4) == 0xf || (nib & 0xf) == 0xf) {
					break;
				}
			}
			if (n < 48) {
				args[n++] = 0;
			}
		}
		else {
			int v = 0;
			if (!cff_decode_int(dict.p, dict.size, &pos, &v)) {
				return 0;
			}
			if (n < 48) {
				args[n++] = v;
			}
		}
	}
	return 0;
}

static iron_ttf_buf_t cff_get_subrs(iron_ttf_buf_t cff, iron_ttf_buf_t fontdict) {
	int priv[2] = {0, 0};
	if (!cff_dict_get_ints(fontdict, 18, 2, priv) || priv[0] <= 0 || priv[1] <= 0) {
		return (iron_ttf_buf_t){NULL, 0};
	}
	iron_ttf_buf_t pdict = cff_slice(cff, priv[1], priv[0]);
	int            subr  = 0;
	if (!cff_dict_get_ints(pdict, 19, 1, &subr) || subr <= 0) {
		return (iron_ttf_buf_t){NULL, 0};
	}
	int pos = priv[1] + subr;
	return cff_read_index(cff, &pos);
}

static iron_ttf_buf_t cff_cid_get_subrs(const iron_ttf_t *info, int glyph) {
	iron_ttf_buf_t fds = info->fdselect;
	if (fds.size < 1) {
		return (iron_ttf_buf_t){NULL, 0};
	}
	int fd  = -1;
	int fmt = fds.p[0];
	if (fmt == 0) {
		if (1 + glyph < fds.size) {
			fd = fds.p[1 + glyph];
		}
	}
	else if (fmt == 3 && fds.size >= 5) {
		int nranges = ttf_u16(fds.p + 1);
		if (3 + nranges * 3 + 2 <= fds.size) {
			int lo = 0, hi = nranges - 1;
			while (lo <= hi) {
				int mid   = (lo + hi) >> 1;
				int start = ttf_u16(fds.p + 3 + mid * 3);
				int end   = ttf_u16(fds.p + 3 + (mid + 1) * 3);
				if (glyph < start) {
					hi = mid - 1;
				}
				else if (glyph >= end) {
					lo = mid + 1;
				}
				else {
					fd = fds.p[3 + mid * 3 + 2];
					break;
				}
			}
		}
	}
	if (fd < 0) {
		return (iron_ttf_buf_t){NULL, 0};
	}
	return cff_get_subrs(info->cff, cff_index_get(info->fontdicts, fd));
}

// --- Initialization ---

int iron_ttf_init(iron_ttf_t *info, const uint8_t *data, int offset) {
	memset(info, 0, sizeof(*info));
	info->data      = data;
	info->fontstart = offset;

	uint32_t cmap = ttf_find_table(data, offset, TTF_TAG('c', 'm', 'a', 'p'), NULL);
	info->loca    = (int)ttf_find_table(data, offset, TTF_TAG('l', 'o', 'c', 'a'), NULL);
	info->head    = (int)ttf_find_table(data, offset, TTF_TAG('h', 'e', 'a', 'd'), NULL);
	info->glyf    = (int)ttf_find_table(data, offset, TTF_TAG('g', 'l', 'y', 'f'), NULL);
	info->hhea    = (int)ttf_find_table(data, offset, TTF_TAG('h', 'h', 'e', 'a'), NULL);
	info->hmtx    = (int)ttf_find_table(data, offset, TTF_TAG('h', 'm', 't', 'x'), NULL);
	info->kern    = (int)ttf_find_table(data, offset, TTF_TAG('k', 'e', 'r', 'n'), NULL);
	info->gpos    = (int)ttf_find_table(data, offset, TTF_TAG('G', 'P', 'O', 'S'), NULL);

	if (!cmap || !info->head || !info->hhea || !info->hmtx) {
		return 0;
	}
	if (info->glyf) {
		if (!info->loca) {
			return 0;
		}
	}
	else {
		uint32_t cff_len = 0;
		uint32_t cff_off = ttf_find_table(data, offset, TTF_TAG('C', 'F', 'F', ' '), &cff_len);
		if (!cff_off || cff_len < 4) {
			return 0;
		}
		info->cff = (iron_ttf_buf_t){data + cff_off, (int)cff_len};
		int pos   = info->cff.p[2];
		cff_read_index(info->cff, &pos); // Name INDEX
		iron_ttf_buf_t topdict_idx = cff_read_index(info->cff, &pos);
		iron_ttf_buf_t topdict     = cff_index_get(topdict_idx, 0);
		cff_read_index(info->cff, &pos); // String INDEX
		info->gsubrs = cff_read_index(info->cff, &pos);

		int cstype = 2, cs_off = 0, fdarray_off = 0, fdselect_off = 0;
		cff_dict_get_ints(topdict, 0x106, 1, &cstype);
		cff_dict_get_ints(topdict, 17, 1, &cs_off);
		cff_dict_get_ints(topdict, 0x124, 1, &fdarray_off);
		cff_dict_get_ints(topdict, 0x125, 1, &fdselect_off);
		if (cstype != 2 || cs_off <= 0) {
			return 0;
		}
		info->subrs = cff_get_subrs(info->cff, topdict);
		if (fdarray_off > 0) {
			if (fdselect_off <= 0) {
				return 0;
			}
			int fdpos       = fdarray_off;
			info->fontdicts = cff_read_index(info->cff, &fdpos);
			info->fdselect  = cff_slice(info->cff, fdselect_off, info->cff.size - fdselect_off);
		}
		int cspos         = cs_off;
		info->charstrings = cff_read_index(info->cff, &cspos);
	}

	uint32_t maxp    = ttf_find_table(data, offset, TTF_TAG('m', 'a', 'x', 'p'), NULL);
	info->num_glyphs = maxp ? ttf_u16(data + maxp + 4) : 0xffff;

	// Select best Unicode cmap subtable (prefer full Unicode formats 12/13 over BMP format 4)
	int num_sub   = ttf_u16(data + cmap + 2);
	int best_prio = 0;
	for (int i = 0; i < num_sub; ++i) {
		const uint8_t *rec = data + cmap + 4 + i * 8;
		uint16_t       pid = ttf_u16(rec);
		uint16_t       eid = ttf_u16(rec + 2);
		int            sub = (int)(cmap + ttf_u32(rec + 4));
		uint16_t       fmt = ttf_u16(data + sub);
		int            ok  = (pid == 3 && (eid == 1 || eid == 10)) || (pid == 0 && eid != 5);
		if (!ok) {
			continue;
		}
		int prio = (fmt == 12 || fmt == 13) ? 3 : (fmt == 4) ? 2 : (fmt == 6 || fmt == 0) ? 1 : 0;
		if (prio >= best_prio && prio > 0) {
			best_prio       = prio;
			info->index_map = sub;
		}
	}
	if (!info->index_map) {
		return 0;
	}
	info->index_to_loc_format = ttf_u16(data + info->head + 50);
	return 1;
}

// --- Metrics & cmap ---

float iron_ttf_scale_for_pixel_height(const iron_ttf_t *info, float pixels) {
	int fheight = ttf_i16(info->data + info->hhea + 4) - ttf_i16(info->data + info->hhea + 6);
	return pixels / (float)fheight;
}

void iron_ttf_get_vmetrics(const iron_ttf_t *info, int *ascent, int *descent, int *line_gap) {
	if (ascent) {
		*ascent = ttf_i16(info->data + info->hhea + 4);
	}
	if (descent) {
		*descent = ttf_i16(info->data + info->hhea + 6);
	}
	if (line_gap) {
		*line_gap = ttf_i16(info->data + info->hhea + 8);
	}
}

void iron_ttf_get_hmetrics(const iron_ttf_t *info, int glyph, int *advance, int *lsb) {
	int num_long = ttf_u16(info->data + info->hhea + 34);
	if (glyph < num_long) {
		if (advance) {
			*advance = ttf_i16(info->data + info->hmtx + 4 * glyph);
		}
		if (lsb) {
			*lsb = ttf_i16(info->data + info->hmtx + 4 * glyph + 2);
		}
	}
	else {
		if (advance) {
			*advance = ttf_i16(info->data + info->hmtx + 4 * (num_long - 1));
		}
		if (lsb) {
			*lsb = ttf_i16(info->data + info->hmtx + 4 * num_long + 2 * (glyph - num_long));
		}
	}
}

int iron_ttf_find_glyph(const iron_ttf_t *info, int cp) {
	const uint8_t *t   = info->data + info->index_map;
	uint16_t       fmt = ttf_u16(t);
	if (fmt == 4) {
		if ((uint32_t)cp > 0xffffu) {
			return 0;
		}
		int            segcount = ttf_u16(t + 6) >> 1;
		const uint8_t *end_code = t + 14;
		int            lo = 0, hi = segcount - 1;
		while (lo < hi) {
			int mid = (lo + hi) >> 1;
			if (ttf_u16(end_code + mid * 2) < cp) {
				lo = mid + 1;
			}
			else {
				hi = mid;
			}
		}
		const uint8_t *start_code = end_code + segcount * 2 + 2;
		uint16_t       start      = ttf_u16(start_code + lo * 2);
		if (cp < start || cp > ttf_u16(end_code + lo * 2)) {
			return 0;
		}
		const uint8_t *id_delta = start_code + segcount * 2;
		const uint8_t *id_range = id_delta + segcount * 2 + lo * 2;
		uint16_t       range    = ttf_u16(id_range);
		int16_t        delta    = ttf_i16(id_delta + lo * 2);
		if (range == 0) {
			return (uint16_t)(cp + delta);
		}
		uint16_t g = ttf_u16(id_range + range + (cp - start) * 2);
		return g ? (uint16_t)(g + delta) : 0;
	}
	if (fmt == 12 || fmt == 13) {
		uint32_t       ngroups = ttf_u32(t + 12);
		const uint8_t *groups  = t + 16;
		uint32_t       lo = 0, hi = ngroups;
		while (lo < hi) {
			uint32_t       mid   = (lo + hi) >> 1;
			const uint8_t *g     = groups + mid * 12;
			uint32_t       start = ttf_u32(g);
			uint32_t       end   = ttf_u32(g + 4);
			if ((uint32_t)cp < start) {
				hi = mid;
			}
			else if ((uint32_t)cp > end) {
				lo = mid + 1;
			}
			else {
				uint32_t gid = ttf_u32(g + 8);
				return fmt == 12 ? (int)(gid + ((uint32_t)cp - start)) : (int)gid;
			}
		}
		return 0;
	}
	if (fmt == 6) {
		uint32_t first = ttf_u16(t + 6);
		uint32_t count = ttf_u16(t + 8);
		if ((uint32_t)cp >= first && (uint32_t)cp < first + count) {
			return ttf_u16(t + 10 + ((uint32_t)cp - first) * 2);
		}
		return 0;
	}
	if (fmt == 0) {
		int bytes = ttf_u16(t + 2);
		return (cp >= 0 && cp < bytes - 6) ? t[6 + cp] : 0;
	}
	return 0;
}

// --- Kerning (kern + GPOS) ---

static int ttf_coverage_index(const uint8_t *cov, int glyph) {
	uint16_t fmt = ttf_u16(cov);
	if (fmt == 1) {
		int lo = 0, hi = (int)ttf_u16(cov + 2) - 1;
		while (lo <= hi) {
			int mid = (lo + hi) >> 1;
			int g   = ttf_u16(cov + 4 + mid * 2);
			if (glyph < g) {
				hi = mid - 1;
			}
			else if (glyph > g) {
				lo = mid + 1;
			}
			else {
				return mid;
			}
		}
	}
	else if (fmt == 2) {
		int lo = 0, hi = (int)ttf_u16(cov + 2) - 1;
		while (lo <= hi) {
			int            mid = (lo + hi) >> 1;
			const uint8_t *r   = cov + 4 + mid * 6;
			int            s   = ttf_u16(r);
			int            e   = ttf_u16(r + 2);
			if (glyph < s) {
				hi = mid - 1;
			}
			else if (glyph > e) {
				lo = mid + 1;
			}
			else {
				return ttf_u16(r + 4) + (glyph - s);
			}
		}
	}
	return -1;
}

static int ttf_class_def(const uint8_t *cd, int glyph) {
	uint16_t fmt = ttf_u16(cd);
	if (fmt == 1) {
		int start = ttf_u16(cd + 2);
		int count = ttf_u16(cd + 4);
		if (glyph >= start && glyph < start + count) {
			return ttf_u16(cd + 6 + (glyph - start) * 2);
		}
	}
	else if (fmt == 2) {
		int lo = 0, hi = (int)ttf_u16(cd + 2) - 1;
		while (lo <= hi) {
			int            mid = (lo + hi) >> 1;
			const uint8_t *r   = cd + 4 + mid * 6;
			int            s   = ttf_u16(r);
			int            e   = ttf_u16(r + 2);
			if (glyph < s) {
				hi = mid - 1;
			}
			else if (glyph > e) {
				lo = mid + 1;
			}
			else {
				return ttf_u16(r + 4);
			}
		}
	}
	return 0;
}

static int ttf_popcount8(uint16_t v) {
	int c = 0;
	for (v &= 0xff; v; v &= v - 1) {
		c++;
	}
	return c;
}

static int ttf_gpos_xadv(const uint8_t *val, uint16_t vf) {
	if (!(vf & 4)) {
		return 0;
	}
	int idx = (vf & 1) + ((vf >> 1) & 1);
	return ttf_i16(val + idx * 2);
}

static int ttf_kern_gpos(const iron_ttf_t *info, int g1, int g2) {
	const uint8_t *gpos = info->data + info->gpos;
	if (ttf_u16(gpos) != 1 || ttf_u16(gpos + 2) > 1) {
		return 0;
	}
	const uint8_t *llist  = gpos + ttf_u16(gpos + 8);
	int            lcount = ttf_u16(llist);
	for (int i = 0; i < lcount; ++i) {
		const uint8_t *lkp  = llist + ttf_u16(llist + 2 + i * 2);
		uint16_t       type = ttf_u16(lkp);
		if (type != 2 && type != 9) {
			continue;
		}
		int scount = ttf_u16(lkp + 4);
		for (int s = 0; s < scount; ++s) {
			const uint8_t *st = lkp + ttf_u16(lkp + 6 + s * 2);
			if (type == 9) {
				if (ttf_u16(st) != 1 || ttf_u16(st + 2) != 2) {
					continue;
				}
				st += ttf_u32(st + 4);
			}
			uint16_t fmt = ttf_u16(st);
			int      cov = ttf_coverage_index(st + ttf_u16(st + 2), g1);
			if (cov < 0) {
				continue;
			}
			uint16_t vf1 = ttf_u16(st + 4);
			uint16_t vf2 = ttf_u16(st + 6);
			if (!(vf1 & 4)) {
				continue;
			}
			int sz1 = ttf_popcount8(vf1) * 2;
			int sz2 = ttf_popcount8(vf2) * 2;
			if (fmt == 1) {
				const uint8_t *ps  = st + ttf_u16(st + 10 + cov * 2);
				int            cnt = ttf_u16(ps);
				int            rec = 2 + sz1 + sz2;
				int            lo = 0, hi = cnt - 1;
				while (lo <= hi) {
					int            mid = (lo + hi) >> 1;
					const uint8_t *p   = ps + 2 + mid * rec;
					int            sg  = ttf_u16(p);
					if (g2 < sg) {
						hi = mid - 1;
					}
					else if (g2 > sg) {
						lo = mid + 1;
					}
					else {
						int v = ttf_gpos_xadv(p + 2, vf1);
						if (v) {
							return v;
						}
						break;
					}
				}
			}
			else if (fmt == 2) {
				int c1  = ttf_class_def(st + ttf_u16(st + 8), g1);
				int c2  = ttf_class_def(st + ttf_u16(st + 10), g2);
				int nc1 = ttf_u16(st + 12);
				int nc2 = ttf_u16(st + 14);
				if (c1 < nc1 && c2 < nc2) {
					int v = ttf_gpos_xadv(st + 16 + (c1 * nc2 + c2) * (sz1 + sz2), vf1);
					if (v) {
						return v;
					}
				}
			}
		}
	}
	return 0;
}

int iron_ttf_get_kern_advance(const iron_ttf_t *info, int glyph1, int glyph2) {
	if (info->gpos) {
		return ttf_kern_gpos(info, glyph1, glyph2);
	}
	if (info->kern) {
		const uint8_t *k = info->data + info->kern;
		if (ttf_u16(k + 2) >= 1 && ttf_u16(k + 8) == 1) {
			uint32_t needle = ((uint32_t)glyph1 << 16) | (uint32_t)glyph2;
			int      lo = 0, hi = (int)ttf_u16(k + 10) - 1;
			while (lo <= hi) {
				int      mid = (lo + hi) >> 1;
				uint32_t key = ttf_u32(k + 18 + mid * 6);
				if (needle < key) {
					hi = mid - 1;
				}
				else if (needle > key) {
					lo = mid + 1;
				}
				else {
					return ttf_i16(k + 22 + mid * 6);
				}
			}
		}
	}
	return 0;
}

// --- TrueType Outlines ---

static int ttf_glyf_offset(const iron_ttf_t *info, int glyph) {
	if (glyph < 0 || glyph >= info->num_glyphs) {
		return -1;
	}
	uint32_t g1, g2;
	if (info->index_to_loc_format == 0) {
		g1 = (uint32_t)ttf_u16(info->data + info->loca + glyph * 2) * 2;
		g2 = (uint32_t)ttf_u16(info->data + info->loca + glyph * 2 + 2) * 2;
	}
	else if (info->index_to_loc_format == 1) {
		g1 = ttf_u32(info->data + info->loca + glyph * 4);
		g2 = ttf_u32(info->data + info->loca + glyph * 4 + 4);
	}
	else {
		return -1;
	}
	return g1 == g2 ? -1 : info->glyf + (int)g1;
}

static inline void ttf_set_vert(iron_ttf_vertex_t *v, uint8_t type, int x, int y, int cx, int cy, int cx1, int cy1) {
	v->type = type;
	v->x    = (int16_t)x;
	v->y    = (int16_t)y;
	v->cx   = (int16_t)cx;
	v->cy   = (int16_t)cy;
	v->cx1  = (int16_t)cx1;
	v->cy1  = (int16_t)cy1;
}

static int ttf_close_contour(iron_ttf_vertex_t *v, int n, int was_off, int start_off, int sx, int sy, int scx, int scy, int cx, int cy) {
	if (start_off) {
		if (was_off) {
			ttf_set_vert(&v[n++], IRON_TTF_VCURVE, (cx + scx) >> 1, (cy + scy) >> 1, cx, cy, 0, 0);
		}
		ttf_set_vert(&v[n++], IRON_TTF_VCURVE, sx, sy, scx, scy, 0, 0);
	}
	else if (was_off) {
		ttf_set_vert(&v[n++], IRON_TTF_VCURVE, sx, sy, cx, cy, 0, 0);
	}
	else {
		ttf_set_vert(&v[n++], IRON_TTF_VLINE, sx, sy, 0, 0, 0, 0);
	}
	return n;
}

static int ttf_get_shape_tt(const iron_ttf_t *info, int glyph, iron_ttf_vertex_t **out_verts, int depth) {
	*out_verts = NULL;
	if (depth > 16) {
		return 0;
	}
	int g = ttf_glyf_offset(info, glyph);
	if (g < 0) {
		return 0;
	}
	const uint8_t *p  = info->data + g;
	int            nc = ttf_i16(p);

	if (nc > 0) {
		const uint8_t *end_pts = p + 10;
		int            ins_len = ttf_u16(end_pts + nc * 2);
		const uint8_t *pts     = end_pts + nc * 2 + 2 + ins_len;
		int            npts    = 1 + ttf_u16(end_pts + (nc - 1) * 2);

		uint8_t  stk_f[256];
		int16_t  stk_x[256], stk_y[256];
		uint8_t *flags = npts <= 256 ? stk_f : (uint8_t *)malloc((size_t)npts);
		int16_t *xs    = npts <= 256 ? stk_x : (int16_t *)malloc((size_t)npts * sizeof(int16_t));
		int16_t *ys    = npts <= 256 ? stk_y : (int16_t *)malloc((size_t)npts * sizeof(int16_t));
		if (!flags || !xs || !ys) {
			if (npts > 256) {
				free(flags);
				free(xs);
				free(ys);
			}
			return 0;
		}

		for (int i = 0; i < npts;) {
			uint8_t fl = *pts++;
			flags[i++] = fl;
			if (fl & 8) {
				int rep = *pts++;
				while (rep-- > 0 && i < npts) {
					flags[i++] = fl;
				}
			}
		}
		int x = 0;
		for (int i = 0; i < npts; ++i) {
			uint8_t fl = flags[i];
			if (fl & 2) {
				int dx = *pts++;
				x += (fl & 16) ? dx : -dx;
			}
			else if (!(fl & 16)) {
				x += ttf_i16(pts);
				pts += 2;
			}
			xs[i] = (int16_t)x;
		}
		int y = 0;
		for (int i = 0; i < npts; ++i) {
			uint8_t fl = flags[i];
			if (fl & 4) {
				int dy = *pts++;
				y += (fl & 32) ? dy : -dy;
			}
			else if (!(fl & 32)) {
				y += ttf_i16(pts);
				pts += 2;
			}
			ys[i] = (int16_t)y;
		}

		iron_ttf_vertex_t *verts = (iron_ttf_vertex_t *)malloc((size_t)(npts + nc * 2 + 2) * sizeof(iron_ttf_vertex_t));
		if (!verts) {
			if (npts > 256) {
				free(flags);
				free(xs);
				free(ys);
			}
			return 0;
		}

		int nv = 0, next_move = 0, j = 0;
		int was_off = 0, start_off = 0;
		int sx = 0, sy = 0, cx = 0, cy = 0, scx = 0, scy = 0;
		for (int i = 0; i < npts; ++i) {
			uint8_t fl = flags[i];
			int     px = xs[i], py = ys[i];
			if (i == next_move) {
				if (i != 0) {
					nv = ttf_close_contour(verts, nv, was_off, start_off, sx, sy, scx, scy, cx, cy);
				}
				start_off = !(fl & 1);
				if (start_off) {
					scx = px;
					scy = py;
					if (i + 1 < npts && !(flags[i + 1] & 1)) {
						sx = (px + xs[i + 1]) >> 1;
						sy = (py + ys[i + 1]) >> 1;
					}
					else if (i + 1 < npts) {
						sx = xs[i + 1];
						sy = ys[i + 1];
						++i;
					}
					else {
						sx = px;
						sy = py;
					}
				}
				else {
					sx = px;
					sy = py;
				}
				ttf_set_vert(&verts[nv++], IRON_TTF_VMOVE, sx, sy, 0, 0, 0, 0);
				was_off   = 0;
				next_move = 1 + ttf_u16(end_pts + j * 2);
				++j;
			}
			else if (!(fl & 1)) {
				if (was_off) {
					ttf_set_vert(&verts[nv++], IRON_TTF_VCURVE, (cx + px) >> 1, (cy + py) >> 1, cx, cy, 0, 0);
				}
				cx      = px;
				cy      = py;
				was_off = 1;
			}
			else {
				if (was_off) {
					ttf_set_vert(&verts[nv++], IRON_TTF_VCURVE, px, py, cx, cy, 0, 0);
				}
				else {
					ttf_set_vert(&verts[nv++], IRON_TTF_VLINE, px, py, 0, 0, 0, 0);
				}
				was_off = 0;
			}
		}
		nv = ttf_close_contour(verts, nv, was_off, start_off, sx, sy, scx, scy, cx, cy);

		if (npts > 256) {
			free(flags);
			free(xs);
			free(ys);
		}
		*out_verts = verts;
		return nv;
	}

	if (nc < 0) {
		const uint8_t     *comp  = p + 10;
		iron_ttf_vertex_t *verts = NULL;
		int                nv = 0, cap = 0;
		int                more = 1;
		while (more) {
			uint16_t fl   = ttf_u16(comp);
			uint16_t gidx = ttf_u16(comp + 2);
			comp += 4;
			float m[6] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
			if (fl & 2) {
				if (fl & 1) {
					m[4] = (float)ttf_i16(comp);
					m[5] = (float)ttf_i16(comp + 2);
					comp += 4;
				}
				else {
					m[4] = (float)(int8_t)comp[0];
					m[5] = (float)(int8_t)comp[1];
					comp += 2;
				}
			}
			else {
				comp += (fl & 1) ? 4 : 2;
			}
			if (fl & 8) {
				m[0] = m[3] = ttf_i16(comp) / 16384.0f;
				comp += 2;
			}
			else if (fl & 64) {
				m[0] = ttf_i16(comp) / 16384.0f;
				m[3] = ttf_i16(comp + 2) / 16384.0f;
				comp += 4;
			}
			else if (fl & 128) {
				m[0] = ttf_i16(comp) / 16384.0f;
				m[1] = ttf_i16(comp + 2) / 16384.0f;
				m[2] = ttf_i16(comp + 4) / 16384.0f;
				m[3] = ttf_i16(comp + 6) / 16384.0f;
				comp += 8;
			}
			iron_ttf_vertex_t *cv  = NULL;
			int                cnv = ttf_get_shape_tt(info, gidx, &cv, depth + 1);
			if (cnv > 0) {
				if (nv + cnv > cap) {
					cap                    = nv + cnv + (cap >> 1);
					iron_ttf_vertex_t *tmp = (iron_ttf_vertex_t *)realloc(verts, (size_t)cap * sizeof(iron_ttf_vertex_t));
					if (!tmp) {
						free(cv);
						free(verts);
						return 0;
					}
					verts = tmp;
				}
				float ox = m[4], oy = m[5];
				if (fl & 0x0800) {
					ox = m[0] * m[4] + m[2] * m[5];
					oy = m[1] * m[4] + m[3] * m[5];
				}
				for (int i = 0; i < cnv; ++i) {
					iron_ttf_vertex_t v = cv[i];
					int16_t           x = v.x, y = v.y;
					v.x = (int16_t)floorf(m[0] * x + m[2] * y + ox + 0.5f);
					v.y = (int16_t)floorf(m[1] * x + m[3] * y + oy + 0.5f);
					if (v.type == IRON_TTF_VCURVE) {
						int16_t cx = v.cx, cy = v.cy;
						v.cx = (int16_t)floorf(m[0] * cx + m[2] * cy + ox + 0.5f);
						v.cy = (int16_t)floorf(m[1] * cx + m[3] * cy + oy + 0.5f);
					}
					verts[nv++] = v;
				}
				free(cv);
			}
			more = fl & 32;
		}
		*out_verts = verts;
		return nv;
	}
	return 0;
}

// --- CFF Type 2 CharString Interpreter ---

typedef struct {
	int                bounds_only, started;
	int                min_x, min_y, max_x, max_y;
	float              x, y, first_x, first_y;
	iron_ttf_vertex_t *verts;
	int                nv, cap;
} cff_cs_t;

static inline void cs_track(cff_cs_t *c, int x, int y) {
	if (!c->started) {
		c->min_x = c->max_x = x;
		c->min_y = c->max_y = y;
		c->started          = 1;
	}
	else {
		if (x < c->min_x) {
			c->min_x = x;
		}
		if (x > c->max_x) {
			c->max_x = x;
		}
		if (y < c->min_y) {
			c->min_y = y;
		}
		if (y > c->max_y) {
			c->max_y = y;
		}
	}
}

static void cs_emit(cff_cs_t *c, uint8_t type, int x, int y, int cx, int cy, int cx1, int cy1) {
	if (c->bounds_only) {
		cs_track(c, x, y);
		if (type == IRON_TTF_VCUBIC) {
			cs_track(c, cx, cy);
			cs_track(c, cx1, cy1);
		}
		return;
	}
	if (c->nv >= c->cap) {
		int                ncap = c->cap ? c->cap * 2 : 64;
		iron_ttf_vertex_t *tmp  = (iron_ttf_vertex_t *)realloc(c->verts, (size_t)ncap * sizeof(iron_ttf_vertex_t));
		if (!tmp) {
			return;
		}
		c->verts = tmp;
		c->cap   = ncap;
	}
	ttf_set_vert(&c->verts[c->nv++], type, x, y, cx, cy, cx1, cy1);
}

static void cs_close(cff_cs_t *c) {
	if (c->first_x != c->x || c->first_y != c->y) {
		cs_emit(c, IRON_TTF_VLINE, (int)c->first_x, (int)c->first_y, 0, 0, 0, 0);
	}
}

static void cs_rmove(cff_cs_t *c, float dx, float dy) {
	cs_close(c);
	c->first_x = c->x = c->x + dx;
	c->first_y = c->y = c->y + dy;
	cs_emit(c, IRON_TTF_VMOVE, (int)c->x, (int)c->y, 0, 0, 0, 0);
}

static void cs_rline(cff_cs_t *c, float dx, float dy) {
	c->x += dx;
	c->y += dy;
	cs_emit(c, IRON_TTF_VLINE, (int)c->x, (int)c->y, 0, 0, 0, 0);
}

static void cs_rcurve(cff_cs_t *c, float dx1, float dy1, float dx2, float dy2, float dx3, float dy3) {
	float cx1 = c->x + dx1, cy1 = c->y + dy1;
	float cx2 = cx1 + dx2, cy2 = cy1 + dy2;
	c->x = cx2 + dx3;
	c->y = cy2 + dy3;
	cs_emit(c, IRON_TTF_VCUBIC, (int)c->x, (int)c->y, (int)cx1, (int)cy1, (int)cx2, (int)cy2);
}

static iron_ttf_buf_t cff_get_subr(iron_ttf_buf_t idx, int n) {
	int count = cff_index_count(idx);
	int bias  = count < 1240 ? 107 : count < 33900 ? 1131 : 32768;
	return cff_index_get(idx, n + bias);
}

static int cff_run_charstring(const iron_ttf_t *info, int glyph, cff_cs_t *c) {
	iron_ttf_buf_t b     = cff_index_get(info->charstrings, glyph);
	iron_ttf_buf_t subrs = info->subrs;
	struct {
		iron_ttf_buf_t buf;
		int            pos;
	} call_stack[10];
	float s[48];
	int   pos = 0, sp = 0, csp = 0, in_hdr = 1, maskbits = 0, has_subrs = 0;

	while (pos < b.size) {
		int     i     = 0;
		int     clear = 1;
		uint8_t b0    = b.p[pos++];
		switch (b0) {
		case 0x13:
		case 0x14:
			if (in_hdr) {
				maskbits += sp >> 1;
			}
			in_hdr = 0;
			pos += (maskbits + 7) >> 3;
			break;
		case 0x01:
		case 0x03:
		case 0x12:
		case 0x17:
			maskbits += sp >> 1;
			break;
		case 0x15:
			in_hdr = 0;
			if (sp < 2) {
				return 0;
			}
			cs_rmove(c, s[sp - 2], s[sp - 1]);
			break;
		case 0x04:
			in_hdr = 0;
			if (sp < 1) {
				return 0;
			}
			cs_rmove(c, 0.0f, s[sp - 1]);
			break;
		case 0x16:
			in_hdr = 0;
			if (sp < 1) {
				return 0;
			}
			cs_rmove(c, s[sp - 1], 0.0f);
			break;
		case 0x05:
			if (sp < 2) {
				return 0;
			}
			for (; i + 1 < sp; i += 2) {
				cs_rline(c, s[i], s[i + 1]);
			}
			break;
		case 0x07:
			if (sp < 1) {
				return 0;
			}
			goto vlineto;
		case 0x06:
			if (sp < 1) {
				return 0;
			}
			for (;;) {
				if (i >= sp) {
					break;
				}
				cs_rline(c, s[i++], 0.0f);
			vlineto:
				if (i >= sp) {
					break;
				}
				cs_rline(c, 0.0f, s[i++]);
			}
			break;
		case 0x1f:
			if (sp < 4) {
				return 0;
			}
			goto hvcurveto;
		case 0x1e:
			if (sp < 4) {
				return 0;
			}
			for (;;) {
				if (i + 3 >= sp) {
					break;
				}
				cs_rcurve(c, 0.0f, s[i], s[i + 1], s[i + 2], s[i + 3], (sp - i == 5) ? s[i + 4] : 0.0f);
				i += 4;
			hvcurveto:
				if (i + 3 >= sp) {
					break;
				}
				cs_rcurve(c, s[i], 0.0f, s[i + 1], s[i + 2], (sp - i == 5) ? s[i + 4] : 0.0f, s[i + 3]);
				i += 4;
			}
			break;
		case 0x08:
			if (sp < 6) {
				return 0;
			}
			for (; i + 5 < sp; i += 6) {
				cs_rcurve(c, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
			}
			break;
		case 0x18:
			if (sp < 8) {
				return 0;
			}
			for (; i + 5 < sp - 2; i += 6) {
				cs_rcurve(c, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
			}
			cs_rline(c, s[i], s[i + 1]);
			break;
		case 0x19:
			if (sp < 8) {
				return 0;
			}
			for (; i + 1 < sp - 6; i += 2) {
				cs_rline(c, s[i], s[i + 1]);
			}
			cs_rcurve(c, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
			break;
		case 0x1a:
		case 0x1b: {
			if (sp < 4) {
				return 0;
			}
			float f = (sp & 1) ? s[i++] : 0.0f;
			for (; i + 3 < sp; i += 4) {
				if (b0 == 0x1b) {
					cs_rcurve(c, s[i], f, s[i + 1], s[i + 2], s[i + 3], 0.0f);
				}
				else {
					cs_rcurve(c, f, s[i], s[i + 1], s[i + 2], 0.0f, s[i + 3]);
				}
				f = 0.0f;
			}
			break;
		}
		case 0x0a:
			if (!has_subrs) {
				if (info->fdselect.size) {
					subrs = cff_cid_get_subrs(info, glyph);
				}
				has_subrs = 1;
			}
			// fallthrough
		case 0x1d: {
			if (sp < 1 || csp >= 10) {
				return 0;
			}
			int v               = (int)s[--sp];
			call_stack[csp].buf = b;
			call_stack[csp].pos = pos;
			csp++;
			b = cff_get_subr(b0 == 0x0a ? subrs : info->gsubrs, v);
			if (!b.size) {
				return 0;
			}
			pos   = 0;
			clear = 0;
			break;
		}
		case 0x0b:
			if (csp <= 0) {
				return 0;
			}
			csp--;
			b     = call_stack[csp].buf;
			pos   = call_stack[csp].pos;
			clear = 0;
			break;
		case 0x0e:
			cs_close(c);
			return 1;
		case 0x0c: {
			if (pos >= b.size) {
				return 0;
			}
			uint8_t b1 = b.p[pos++];
			if (b1 == 0x22 && sp >= 7) {
				cs_rcurve(c, s[0], 0.0f, s[1], s[2], s[3], 0.0f);
				cs_rcurve(c, s[4], 0.0f, s[5], -s[2], s[6], 0.0f);
			}
			else if (b1 == 0x23 && sp >= 13) {
				cs_rcurve(c, s[0], s[1], s[2], s[3], s[4], s[5]);
				cs_rcurve(c, s[6], s[7], s[8], s[9], s[10], s[11]);
			}
			else if (b1 == 0x24 && sp >= 9) {
				cs_rcurve(c, s[0], s[1], s[2], s[3], s[4], 0.0f);
				cs_rcurve(c, s[5], 0.0f, s[6], s[7], s[8], -(s[1] + s[3] + s[7]));
			}
			else if (b1 == 0x25 && sp >= 11) {
				float dx  = s[0] + s[2] + s[4] + s[6] + s[8];
				float dy  = s[1] + s[3] + s[5] + s[7] + s[9];
				float d6x = fabsf(dx) > fabsf(dy) ? s[10] : -dx;
				float d6y = fabsf(dx) > fabsf(dy) ? -dy : s[10];
				cs_rcurve(c, s[0], s[1], s[2], s[3], s[4], s[5]);
				cs_rcurve(c, s[6], s[7], s[8], s[9], d6x, d6y);
			}
			else {
				return 0;
			}
			break;
		}
		default: {
			float f;
			if (b0 == 255) {
				if (pos + 4 > b.size) {
					return 0;
				}
				f = (float)(int32_t)ttf_u32(b.p + pos) / 65536.0f;
				pos += 4;
			}
			else if (b0 == 28 || b0 >= 32) {
				pos--;
				int iv = 0;
				if (!cff_decode_int(b.p, b.size, &pos, &iv)) {
					return 0;
				}
				f = (float)(int16_t)iv;
			}
			else {
				return 0;
			}
			if (sp >= 48) {
				return 0;
			}
			s[sp++] = f;
			clear   = 0;
			break;
		}
		}
		if (clear) {
			sp = 0;
		}
	}
	return 0;
}

int iron_ttf_get_glyph_box(const iron_ttf_t *info, int glyph, int *x0, int *y0, int *x1, int *y1) {
	if (info->cff.size) {
		cff_cs_t c    = {0};
		c.bounds_only = 1;
		if (!cff_run_charstring(info, glyph, &c) || !c.started) {
			return 0;
		}
		if (x0) {
			*x0 = c.min_x;
		}
		if (y0) {
			*y0 = c.min_y;
		}
		if (x1) {
			*x1 = c.max_x;
		}
		if (y1) {
			*y1 = c.max_y;
		}
		return 1;
	}
	int g = ttf_glyf_offset(info, glyph);
	if (g < 0) {
		return 0;
	}
	if (x0) {
		*x0 = ttf_i16(info->data + g + 2);
	}
	if (y0) {
		*y0 = ttf_i16(info->data + g + 4);
	}
	if (x1) {
		*x1 = ttf_i16(info->data + g + 6);
	}
	if (y1) {
		*y1 = ttf_i16(info->data + g + 8);
	}
	return 1;
}

int iron_ttf_get_glyph_shape(const iron_ttf_t *info, int glyph, iron_ttf_vertex_t **verts) {
	if (!info->cff.size) {
		return ttf_get_shape_tt(info, glyph, verts, 0);
	}
	cff_cs_t c = {0};
	if (!cff_run_charstring(info, glyph, &c)) {
		free(c.verts);
		*verts = NULL;
		return 0;
	}
	*verts = c.verts;
	return c.nv;
}

void iron_ttf_free_shape(iron_ttf_vertex_t *verts) {
	free(verts);
}

// --- Direct Analytical Anti-Aliased Rasterizer ---

static void ttf_raster_edge(float *accum, int w, int h, float x0, float y0, float x1, float y1) {
	float dir = 1.0f;
	if (y0 == y1) {
		return;
	}
	if (y0 > y1) {
		float t;
		t   = x0;
		x0  = x1;
		x1  = t;
		t   = y0;
		y0  = y1;
		y1  = t;
		dir = -1.0f;
	}
	if (y1 <= 0.0f || y0 >= (float)h) {
		return;
	}
	float dx_dy = (x1 - x0) / (y1 - y0);
	if (y0 < 0.0f) {
		x0 -= y0 * dx_dy;
		y0 = 0.0f;
	}
	if (y1 > (float)h) {
		x1 += ((float)h - y1) * dx_dy;
		y1 = (float)h;
	}

	int   row_stride = w + 1;
	int   iy         = (int)y0;
	float cy         = y0;
	float cx         = x0;
	while (cy < y1 && iy < h) {
		float ny = (float)(iy + 1);
		float nx;
		if (ny >= y1) {
			ny = y1;
			nx = x1;
		}
		else {
			nx = x0 + (ny - y0) * dx_dy;
		}
		float  sdy = dir * (ny - cy);
		float *row = accum + iy * row_stride;
		float  xl  = cx < nx ? cx : nx;
		float  xr  = cx < nx ? nx : cx;

		if (xr <= 0.0f) {
			row[0] += sdy;
		}
		else if (xl < (float)w) {
			int ix = xl > 0.0f ? (int)xl : 0;
			if (xl >= 0.0f && xr <= (float)(ix + 1) && ix < w) {
				float xm = 0.5f * (xl + xr);
				row[ix] += sdy * ((float)(ix + 1) - xm);
				row[ix + 1] += sdy * (xm - (float)ix);
			}
			else {
				float dy_dx = sdy / (xr - xl);
				if (xl < 0.0f) {
					row[0] += -xl * dy_dx;
					xl = 0.0f;
					ix = 0;
				}
				if (xr > (float)w) {
					xr = (float)w;
				}
				float px = xl;
				while (px < xr && ix < w) {
					float next_x = (float)(ix + 1);
					if (next_x > xr) {
						next_x = xr;
					}
					float sub = (next_x - px) * dy_dx;
					float xm  = 0.5f * (px + next_x);
					row[ix] += sub * ((float)(ix + 1) - xm);
					row[ix + 1] += sub * (xm - (float)ix);
					px = next_x;
					ix++;
				}
			}
		}
		cx = nx;
		cy = ny;
		iy++;
	}
}

static void ttf_raster_quad(float *accum, int w, int h, float x0, float y0, float cx, float cy, float x1, float y1, float inv_2flat) {
	float dx = x0 - 2.0f * cx + x1;
	float dy = y0 - 2.0f * cy + y1;
	float d2 = dx * dx + dy * dy;
	float t2 = d2 * (inv_2flat * inv_2flat);
	int   n  = 1;
	if (t2 > 1.0f) {
		n = (int)ceilf(sqrtf(sqrtf(t2)));
		if (n > 64) {
			n = 64;
		}
	}
	if (n <= 1) {
		ttf_raster_edge(accum, w, h, x0, y0, x1, y1);
		return;
	}
	float dt  = 1.0f / (float)n;
	float ddx = dx * (dt * dt);
	float ddy = dy * (dt * dt);
	float vx  = (cx - x0) * (2.0f * dt) + ddx;
	float vy  = (cy - y0) * (2.0f * dt) + ddy;
	ddx *= 2.0f;
	ddy *= 2.0f;
	float px = x0, py = y0;
	for (int i = 1; i < n; ++i) {
		float nx = px + vx;
		float ny = py + vy;
		ttf_raster_edge(accum, w, h, px, py, nx, ny);
		px = nx;
		py = ny;
		vx += ddx;
		vy += ddy;
	}
	ttf_raster_edge(accum, w, h, px, py, x1, y1);
}

static void ttf_raster_cubic(float *accum, int w, int h, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, float flat) {
	float ax = x0 - 2.0f * x1 + x2, ay = y0 - 2.0f * y1 + y2;
	float bx = x1 - 2.0f * x2 + x3, by = y1 - 2.0f * y2 + y3;
	float d2 = ax * ax + ay * ay;
	float e2 = bx * bx + by * by;
	if (e2 > d2) {
		d2 = e2;
	}
	float inv = 1.5f / flat;
	float t2  = d2 * (inv * inv);
	int   n   = 1;
	if (t2 > 1.0f) {
		n = (int)ceilf(sqrtf(sqrtf(t2)));
		if (n > 64) {
			n = 64;
		}
	}
	if (n <= 1) {
		ttf_raster_edge(accum, w, h, x0, y0, x3, y3);
		return;
	}
	float dt = 1.0f / (float)n;
	float px = x0, py = y0;
	for (int i = 1; i < n; ++i) {
		float t  = i * dt;
		float u  = 1.0f - t;
		float u2 = u * u, t2v = t * t;
		float nx = u2 * u * x0 + 3.0f * u2 * t * x1 + 3.0f * u * t2v * x2 + t2v * t * x3;
		float ny = u2 * u * y0 + 3.0f * u2 * t * y1 + 3.0f * u * t2v * y2 + t2v * t * y3;
		ttf_raster_edge(accum, w, h, px, py, nx, ny);
		px = nx;
		py = ny;
	}
	ttf_raster_edge(accum, w, h, px, py, x3, y3);
}

void iron_ttf_rasterize(iron_ttf_bitmap_t *bm, float flatness, const iron_ttf_vertex_t *verts, int num_verts, float scale_x, float scale_y, float shift_x,
                        float shift_y, int x_off, int y_off, int invert) {
	int w = bm->w, h = bm->h;
	if (w <= 0 || h <= 0 || num_verts <= 0) {
		return;
	}
	float  stack_buf[4096];
	size_t need  = (size_t)(w + 1) * (size_t)h;
	float *accum = need <= 4096 ? stack_buf : (float *)malloc(need * sizeof(float));
	if (!accum) {
		return;
	}
	memset(accum, 0, need * sizeof(float));

	float sy        = invert ? -scale_y : scale_y;
	float ox        = shift_x - (float)x_off;
	float oy        = shift_y - (float)y_off;
	float flat      = flatness > 0.01f ? flatness : 0.01f;
	float inv_2flat = 0.5f / flat;

	float sx = 0.0f, sy0 = 0.0f, px = 0.0f, py = 0.0f;
	int   in_contour = 0;

	for (int i = 0; i < num_verts; ++i) {
		const iron_ttf_vertex_t *v  = &verts[i];
		float                    vx = v->x * scale_x + ox;
		float                    vy = v->y * sy + oy;
		if (v->type == IRON_TTF_VMOVE) {
			if (in_contour) {
				ttf_raster_edge(accum, w, h, px, py, sx, sy0);
			}
			sx = px = vx;
			sy0 = py   = vy;
			in_contour = 1;
		}
		else if (v->type == IRON_TTF_VLINE) {
			ttf_raster_edge(accum, w, h, px, py, vx, vy);
			px = vx;
			py = vy;
		}
		else if (v->type == IRON_TTF_VCURVE) {
			float cx = v->cx * scale_x + ox;
			float cy = v->cy * sy + oy;
			ttf_raster_quad(accum, w, h, px, py, cx, cy, vx, vy, inv_2flat);
			px = vx;
			py = vy;
		}
		else if (v->type == IRON_TTF_VCUBIC) {
			float cx  = v->cx * scale_x + ox;
			float cy  = v->cy * sy + oy;
			float cx1 = v->cx1 * scale_x + ox;
			float cy1 = v->cy1 * sy + oy;
			ttf_raster_cubic(accum, w, h, px, py, cx, cy, cx1, cy1, vx, vy, flat);
			px = vx;
			py = vy;
		}
	}
	if (in_contour) {
		ttf_raster_edge(accum, w, h, px, py, sx, sy0);
	}

	int row_stride = w + 1;
	for (int y = 0; y < h; ++y) {
		const float *row = accum + y * row_stride;
		uint8_t     *dst = bm->pixels + y * bm->stride;
		float        sum = 0.0f;
		for (int x = 0; x < w; ++x) {
			sum += row[x];
			float a = fabsf(sum);
			if (a > 1.0f) {
				a = 1.0f;
			}
			dst[x] = (uint8_t)(a * 255.0f + 0.5f);
		}
	}

	if (accum != stack_buf) {
		free(accum);
	}
}

#endif
