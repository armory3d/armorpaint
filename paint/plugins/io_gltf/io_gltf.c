#include "engine.h"
#include "iron_array.h"
#include "iron_file.h"
#include "iron_obj.h"
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Minimal single-pass JSON reader

typedef struct {
	const char *p, *end;
	bool        err;
} jp_t;

static void jp_ws(jp_t *j) {
	while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\r' || *j->p == '\n')) {
		j->p++;
	}
}

static bool jp_eq(const char *s, size_t n, const char *lit) {
	return strlen(lit) == n && memcmp(s, lit, n) == 0;
}

static bool jp_ch(jp_t *j, char c) {
	jp_ws(j);
	if (j->p < j->end && *j->p == c) {
		j->p++;
		return true;
	}
	j->err = true;
	return false;
}

static bool jp_raw_str(jp_t *j, const char **s, size_t *n) {
	jp_ws(j);
	if (j->p + 4 <= j->end && memcmp(j->p, "null", 4) == 0) {
		j->p += 4;
		*s = NULL;
		*n = 0;
		return true;
	}
	if (!jp_ch(j, '"')) {
		return false;
	}
	const char *st = j->p;
	while (j->p < j->end) {
		char c = *j->p++;
		if (c == '\\') {
			if (j->p++ >= j->end) {
				break;
			}
		}
		else if (c == '"') {
			*s = st;
			*n = (size_t)(j->p - 1 - st);
			return true;
		}
	}
	j->err = true;
	return false;
}

static int jp_hex(const char *s, int cnt) {
	int v = 0;
	for (int i = 0; i < cnt; i++) {
		unsigned char c = (unsigned char)s[i];
		int           d = (c >= '0' && c <= '9') ? c - '0' : ((c | 32) >= 'a' && (c | 32) <= 'f') ? (c | 32) - 'a' + 10 : -1;
		if (d < 0) {
			return -1;
		}
		v = (v << 4) | d;
	}
	return v;
}

static char *jp_unescape(const char *s, size_t len) {
	char  *o = (char *)malloc(len + 1);
	size_t n = 0;
	for (size_t i = 0; i < len; i++) {
		char c = s[i];
		if (c == '\\' && i + 1 < len) {
			char e = s[++i];
			if (e == 'u' && i + 4 < len) {
				int cp = jp_hex(s + i + 1, 4);
				if (cp >= 0) {
					i += 4;
					if (cp < 0x80) {
						o[n++] = (char)cp;
					}
					else if (cp < 0x800) {
						o[n++] = (char)(0xc0 | (cp >> 6));
						o[n++] = (char)(0x80 | (cp & 0x3f));
					}
					else {
						o[n++] = (char)(0xe0 | (cp >> 12));
						o[n++] = (char)(0x80 | ((cp >> 6) & 0x3f));
						o[n++] = (char)(0x80 | (cp & 0x3f));
					}
					continue;
				}
			}
			c = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == 'b' ? '\b' : e == 'f' ? '\f' : e;
		}
		o[n++] = c;
	}
	o[n] = '\0';
	return o;
}

static char *jp_str(jp_t *j) {
	const char *s;
	size_t      n;
	return (jp_raw_str(j, &s, &n) && s != NULL) ? jp_unescape(s, n) : NULL;
}

static bool jp_next(jp_t *j, bool *first, char open, char close) {
	if (j->err) {
		return false;
	}
	jp_ws(j);
	if (*first) {
		*first = false;
		if (!jp_ch(j, open)) {
			return false;
		}
		jp_ws(j);
		if (j->p < j->end && *j->p == close) {
			j->p++;
			return false;
		}
		return true;
	}
	if (j->p < j->end && *j->p == ',') {
		j->p++;
		return true;
	}
	jp_ch(j, close);
	return false;
}

static bool jp_key(jp_t *j, bool *first, const char **k, size_t *kl) {
	return jp_next(j, first, '{', '}') && jp_raw_str(j, k, kl) && *k != NULL && jp_ch(j, ':');
}

static float jp_float(jp_t *j) {
	jp_ws(j);
	char b[64];
	int  n = 0;
	while (j->p < j->end && ((unsigned)(*j->p - '0') < 10u || *j->p == '-' || *j->p == '+' || *j->p == '.' || *j->p == 'e' || *j->p == 'E')) {
		if (n < 63) {
			b[n++] = *j->p;
		}
		j->p++;
	}
	if (n == 0) {
		j->err = true;
		return 0.0f;
	}
	b[n] = '\0';
	return strtof(b, NULL);
}

static int64_t jp_int(jp_t *j) {
	jp_ws(j);
	const char *save = j->p;
	bool        neg  = (j->p < j->end && *j->p == '-');
	if (neg) {
		j->p++;
	}
	const char *st = j->p;
	int64_t     v  = 0;
	while (j->p < j->end && (unsigned)(*j->p - '0') < 10u) {
		v = v * 10 + (*j->p++ - '0');
	}
	if (j->p == st) {
		j->err = true;
		return 0;
	}
	if (j->p < j->end && (*j->p == '.' || *j->p == 'e' || *j->p == 'E')) {
		j->p = save;
		return (int64_t)jp_float(j);
	}
	return neg ? -v : v;
}

static bool jp_bool(jp_t *j) {
	jp_ws(j);
	if (j->p + 4 <= j->end && memcmp(j->p, "true", 4) == 0) {
		j->p += 4;
		return true;
	}
	if (j->p + 5 <= j->end && memcmp(j->p, "false", 5) == 0) {
		j->p += 5;
		return false;
	}
	j->err = true;
	return false;
}

static void jp_skip(jp_t *j) {
	int depth = 0;
	do {
		jp_ws(j);
		if (j->p >= j->end) {
			j->err = true;
			return;
		}
		char c = *j->p++;
		if (c == '{' || c == '[') {
			depth++;
		}
		else if (c == '}' || c == ']') {
			if (depth-- == 0) {
				j->err = true;
				return;
			}
		}
		else if (c == '"') {
			const char *s;
			size_t      n;
			j->p--;
			if (!jp_raw_str(j, &s, &n)) {
				return;
			}
		}
		else if (c == ':' || c == ',') {
			if (depth == 0) {
				j->err = true;
				return;
			}
		}
		else {
			while (j->p < j->end && *j->p != ',' && *j->p != '}' && *j->p != ']' && *j->p != ' ' && *j->p != '\t' && *j->p != '\r' && *j->p != '\n') {
				j->p++;
			}
		}
	} while (depth > 0 && !j->err);
}

#define JP_ARR(j)        for (bool _f = true; jp_next((j), &_f, '[', ']');)
#define JP_OBJ(j, k, kl) for (bool _f = true; jp_key((j), &_f, &(k), &(kl));)

static void *gltf_grow(void *p, int n, int *cap, size_t esz) {
	if (n >= *cap) {
		*cap = *cap ? *cap * 2 : 8;
		p    = realloc(p, (size_t)*cap * esz);
	}
	return p;
}
#define GLTF_PUSH(a, n, c, v)                                 \
	do {                                                      \
		(a)        = gltf_grow((a), (n), &(c), sizeof(*(a))); \
		(a)[(n)++] = (v);                                     \
	} while (0)

// Minimal glTF 2.0 data (only features used by ArmorPaint)

typedef struct {
	uint8_t    *data;
	size_t      size, uri_len;
	const char *uri;
	buffer_t   *mapped;
	bool        owned, is_glb;
} gltf_buf_t;

typedef struct {
	int    buffer;
	size_t offset, size, stride;
} gltf_view_t;

typedef struct {
	int    view, comp_type, num_comp;
	size_t offset, count;
	bool   normalized;
} gltf_acc_t;

typedef struct {
	int indices, pos, nor, tex, joints, weights;
} gltf_prim_t;

typedef struct {
	char        *name;
	gltf_prim_t *prims;
	int          prims_count, prims_cap;
} gltf_mesh_t;

typedef struct {
	char *name;
	int   mesh, skin, parent, *children, children_count, children_cap;
	float mat[16], trans[3], rot[4], scale[3];
	bool  has_mat;
} gltf_node_t;

typedef struct {
	int base_color, metallic_roughness, normal, occlusion;
} gltf_mat_t;

typedef struct {
	int ibm, *joints, joints_count, joints_cap;
} gltf_skin_t;

typedef struct {
	int  output;
	bool cubic;
} gltf_sampler_t;

typedef struct {
	int sampler, target_node, target_path;
} gltf_chan_t;

typedef struct {
	gltf_sampler_t *samplers;
	int             samplers_count, samplers_cap;
	gltf_chan_t    *channels;
	int             channels_count, channels_cap;
} gltf_anim_t;

typedef struct {
	gltf_buf_t  *buffers;
	int          buffers_count, buffers_cap;
	gltf_view_t *views;
	int          views_count, views_cap;
	gltf_acc_t  *accessors;
	int          accessors_count, accessors_cap;
	gltf_mesh_t *meshes;
	int          meshes_count, meshes_cap;
	gltf_node_t *nodes;
	int          nodes_count, nodes_cap;
	int         *images, images_count, images_cap;
	int         *textures, textures_count, textures_cap;
	gltf_mat_t  *materials;
	int          materials_count, materials_cap;
	gltf_skin_t *skins;
	int          skins_count, skins_cap;
	gltf_anim_t *anims;
	int          anims_count, anims_cap;
	size_t       bin_offset, bin_size;
	bool         has_bin;
} gltf_t;

static void gltf_free(gltf_t *g) {
	for (int i = 0; i < g->buffers_count; i++) {
		if (g->buffers[i].mapped != NULL) {
			iron_file_unmap(g->buffers[i].mapped);
		}
		else if (g->buffers[i].owned) {
			free(g->buffers[i].data);
		}
	}
	for (int i = 0; i < g->meshes_count; i++) {
		free(g->meshes[i].name);
		free(g->meshes[i].prims);
	}
	for (int i = 0; i < g->nodes_count; i++) {
		free(g->nodes[i].name);
		free(g->nodes[i].children);
	}
	for (int i = 0; i < g->skins_count; i++) {
		free(g->skins[i].joints);
	}
	for (int i = 0; i < g->anims_count; i++) {
		free(g->anims[i].samplers);
		free(g->anims[i].channels);
	}
	free(g->buffers);
	free(g->views);
	free(g->accessors);
	free(g->meshes);
	free(g->nodes);
	free(g->images);
	free(g->textures);
	free(g->materials);
	free(g->skins);
	free(g->anims);
	memset(g, 0, sizeof(*g));
}

static int gltf_obj_int(jp_t *j, const char *field) {
	int         idx = -1;
	const char *k;
	size_t      kl;
	JP_OBJ(j, k, kl) {
		if (jp_eq(k, kl, field))
			idx = (int)jp_int(j);
		else
			jp_skip(j);
	}
	return idx;
}

static void gltf_parse_id_arr(jp_t *j, const char *field, int **a, int *n, int *c) {
	JP_ARR(j) {
		int v = gltf_obj_int(j, field);
		GLTF_PUSH(*a, *n, *c, v);
	}
}

static void gltf_int_arr(jp_t *j, int **a, int *n, int *c) {
	JP_ARR(j) {
		int v = (int)jp_int(j);
		GLTF_PUSH(*a, *n, *c, v);
	}
}

static void gltf_float_arr(jp_t *j, float *dst, int max_n) {
	int i = 0;
	JP_ARR(j) {
		float v = jp_float(j);
		if (i < max_n) {
			dst[i] = v;
		}
		i++;
	}
}

static bool gltf_parse_json(gltf_t *g, const char *json, size_t len) {
	if (len >= 3 && (uint8_t)json[0] == 0xEF && (uint8_t)json[1] == 0xBB && (uint8_t)json[2] == 0xBF) {
		json += 3;
		len -= 3;
	}
	jp_t        jv = {json, json + len, false};
	jp_t       *j  = &jv;
	const char *rk, *k, *k2, *k3;
	size_t      rkl, kl, kl2, kl3;

	JP_OBJ(j, rk, rkl) {
		if (jp_eq(rk, rkl, "buffers")) {
			JP_ARR(j) {
				gltf_buf_t b = {0};
				JP_OBJ(j, k, kl) {
					if (jp_eq(k, kl, "byteLength"))
						b.size = (size_t)jp_int(j);
					else if (jp_eq(k, kl, "uri"))
						jp_raw_str(j, &b.uri, &b.uri_len);
					else
						jp_skip(j);
				}
				GLTF_PUSH(g->buffers, g->buffers_count, g->buffers_cap, b);
			}
		}
		else if (jp_eq(rk, rkl, "bufferViews")) {
			JP_ARR(j) {
				gltf_view_t v = {0};
				JP_OBJ(j, k, kl) {
					if (jp_eq(k, kl, "buffer"))
						v.buffer = (int)jp_int(j);
					else if (jp_eq(k, kl, "byteOffset"))
						v.offset = (size_t)jp_int(j);
					else if (jp_eq(k, kl, "byteLength"))
						v.size = (size_t)jp_int(j);
					else if (jp_eq(k, kl, "byteStride"))
						v.stride = (size_t)jp_int(j);
					else
						jp_skip(j);
				}
				GLTF_PUSH(g->views, g->views_count, g->views_cap, v);
			}
		}
		else if (jp_eq(rk, rkl, "accessors")) {
			JP_ARR(j) {
				gltf_acc_t a = {.view = -1};
				JP_OBJ(j, k, kl) {
					if (jp_eq(k, kl, "bufferView"))
						a.view = (int)jp_int(j);
					else if (jp_eq(k, kl, "byteOffset"))
						a.offset = (size_t)jp_int(j);
					else if (jp_eq(k, kl, "componentType"))
						a.comp_type = (int)jp_int(j);
					else if (jp_eq(k, kl, "count"))
						a.count = (size_t)jp_int(j);
					else if (jp_eq(k, kl, "normalized"))
						a.normalized = jp_bool(j);
					else if (jp_eq(k, kl, "type")) {
						const char *ts;
						size_t      tl;
						if (jp_raw_str(j, &ts, &tl) && ts != NULL) {
							a.num_comp = jp_eq(ts, tl, "SCALAR")                            ? 1
							             : jp_eq(ts, tl, "VEC2")                            ? 2
							             : jp_eq(ts, tl, "VEC3")                            ? 3
							             : (jp_eq(ts, tl, "VEC4") || jp_eq(ts, tl, "MAT2")) ? 4
							             : jp_eq(ts, tl, "MAT3")                            ? 9
							             : jp_eq(ts, tl, "MAT4")                            ? 16
							                                                                : 0;
						}
					}
					else
						jp_skip(j);
				}
				GLTF_PUSH(g->accessors, g->accessors_count, g->accessors_cap, a);
			}
		}
		else if (jp_eq(rk, rkl, "meshes")) {
			JP_ARR(j) {
				gltf_mesh_t m = {0};
				JP_OBJ(j, k, kl) {
					if (jp_eq(k, kl, "name")) {
						free(m.name);
						m.name = jp_str(j);
					}
					else if (jp_eq(k, kl, "primitives")) {
						JP_ARR(j) {
							gltf_prim_t p = {-1, -1, -1, -1, -1, -1};
							JP_OBJ(j, k2, kl2) {
								if (jp_eq(k2, kl2, "indices"))
									p.indices = (int)jp_int(j);
								else if (jp_eq(k2, kl2, "attributes")) {
									JP_OBJ(j, k3, kl3) {
										if (jp_eq(k3, kl3, "POSITION"))
											p.pos = (int)jp_int(j);
										else if (jp_eq(k3, kl3, "NORMAL"))
											p.nor = (int)jp_int(j);
										else if (jp_eq(k3, kl3, "TEXCOORD_0"))
											p.tex = (int)jp_int(j);
										else if (jp_eq(k3, kl3, "JOINTS_0"))
											p.joints = (int)jp_int(j);
										else if (jp_eq(k3, kl3, "WEIGHTS_0"))
											p.weights = (int)jp_int(j);
										else
											jp_skip(j);
									}
								}
								else
									jp_skip(j);
							}
							GLTF_PUSH(m.prims, m.prims_count, m.prims_cap, p);
						}
					}
					else
						jp_skip(j);
				}
				GLTF_PUSH(g->meshes, g->meshes_count, g->meshes_cap, m);
			}
		}
		else if (jp_eq(rk, rkl, "nodes")) {
			JP_ARR(j) {
				gltf_node_t n = {.mesh = -1, .skin = -1, .parent = -1, .rot = {0, 0, 0, 1}, .scale = {1, 1, 1}};
				JP_OBJ(j, k, kl) {
					if (jp_eq(k, kl, "name")) {
						free(n.name);
						n.name = jp_str(j);
					}
					else if (jp_eq(k, kl, "mesh"))
						n.mesh = (int)jp_int(j);
					else if (jp_eq(k, kl, "skin"))
						n.skin = (int)jp_int(j);
					else if (jp_eq(k, kl, "children"))
						gltf_int_arr(j, &n.children, &n.children_count, &n.children_cap);
					else if (jp_eq(k, kl, "matrix")) {
						gltf_float_arr(j, n.mat, 16);
						n.has_mat = true;
					}
					else if (jp_eq(k, kl, "translation"))
						gltf_float_arr(j, n.trans, 3);
					else if (jp_eq(k, kl, "rotation"))
						gltf_float_arr(j, n.rot, 4);
					else if (jp_eq(k, kl, "scale"))
						gltf_float_arr(j, n.scale, 3);
					else
						jp_skip(j);
				}
				GLTF_PUSH(g->nodes, g->nodes_count, g->nodes_cap, n);
			}
		}
		else if (jp_eq(rk, rkl, "images"))
			gltf_parse_id_arr(j, "bufferView", &g->images, &g->images_count, &g->images_cap);
		else if (jp_eq(rk, rkl, "textures"))
			gltf_parse_id_arr(j, "source", &g->textures, &g->textures_count, &g->textures_cap);
		else if (jp_eq(rk, rkl, "materials")) {
			JP_ARR(j) {
				gltf_mat_t m = {-1, -1, -1, -1};
				JP_OBJ(j, k, kl) {
					if (jp_eq(k, kl, "pbrMetallicRoughness")) {
						JP_OBJ(j, k2, kl2) {
							if (jp_eq(k2, kl2, "baseColorTexture"))
								m.base_color = gltf_obj_int(j, "index");
							else if (jp_eq(k2, kl2, "metallicRoughnessTexture"))
								m.metallic_roughness = gltf_obj_int(j, "index");
							else
								jp_skip(j);
						}
					}
					else if (jp_eq(k, kl, "normalTexture"))
						m.normal = gltf_obj_int(j, "index");
					else if (jp_eq(k, kl, "occlusionTexture"))
						m.occlusion = gltf_obj_int(j, "index");
					else
						jp_skip(j);
				}
				GLTF_PUSH(g->materials, g->materials_count, g->materials_cap, m);
			}
		}
		else if (jp_eq(rk, rkl, "skins")) {
			JP_ARR(j) {
				gltf_skin_t s = {.ibm = -1};
				JP_OBJ(j, k, kl) {
					if (jp_eq(k, kl, "inverseBindMatrices"))
						s.ibm = (int)jp_int(j);
					else if (jp_eq(k, kl, "joints"))
						gltf_int_arr(j, &s.joints, &s.joints_count, &s.joints_cap);
					else
						jp_skip(j);
				}
				GLTF_PUSH(g->skins, g->skins_count, g->skins_cap, s);
			}
		}
		else if (jp_eq(rk, rkl, "animations")) {
			JP_ARR(j) {
				gltf_anim_t a = {0};
				JP_OBJ(j, k, kl) {
					if (jp_eq(k, kl, "samplers")) {
						JP_ARR(j) {
							gltf_sampler_t sp = {.output = -1};
							JP_OBJ(j, k2, kl2) {
								if (jp_eq(k2, kl2, "output"))
									sp.output = (int)jp_int(j);
								else if (jp_eq(k2, kl2, "interpolation")) {
									const char *is;
									size_t      il;
									if (jp_raw_str(j, &is, &il) && is != NULL && jp_eq(is, il, "CUBICSPLINE")) {
										sp.cubic = true;
									}
								}
								else
									jp_skip(j);
							}
							GLTF_PUSH(a.samplers, a.samplers_count, a.samplers_cap, sp);
						}
					}
					else if (jp_eq(k, kl, "channels")) {
						JP_ARR(j) {
							gltf_chan_t ch = {-1, -1, 0};
							JP_OBJ(j, k2, kl2) {
								if (jp_eq(k2, kl2, "sampler"))
									ch.sampler = (int)jp_int(j);
								else if (jp_eq(k2, kl2, "target")) {
									JP_OBJ(j, k3, kl3) {
										if (jp_eq(k3, kl3, "node"))
											ch.target_node = (int)jp_int(j);
										else if (jp_eq(k3, kl3, "path")) {
											const char *ps;
											size_t      pl;
											if (jp_raw_str(j, &ps, &pl) && ps != NULL) {
												ch.target_path = jp_eq(ps, pl, "translation") ? 1
												                 : jp_eq(ps, pl, "rotation")  ? 2
												                 : jp_eq(ps, pl, "scale")     ? 3
												                                              : 0;
											}
										}
										else
											jp_skip(j);
									}
								}
								else
									jp_skip(j);
							}
							GLTF_PUSH(a.channels, a.channels_count, a.channels_cap, ch);
						}
					}
					else
						jp_skip(j);
				}
				GLTF_PUSH(g->anims, g->anims_count, g->anims_cap, a);
			}
		}
		else {
			jp_skip(j);
		}
	}

	if (j->err) {
		return false;
	}
	for (int i = 0; i < g->nodes_count; i++) {
		for (int c = 0; c < g->nodes[i].children_count; c++) {
			int ci = g->nodes[i].children[c];
			if (ci >= 0 && ci < g->nodes_count) {
				g->nodes[ci].parent = i;
			}
		}
	}
	return true;
}

// Buffer loading (GLB binary chunk, base64 data URI, relative file URI)

static uint8_t *gltf_decode_base64(const char *src, size_t src_len, size_t out_size) {
	static const int8_t lut[128] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
	                                -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, -1, -1, 63, 52, 53, 54, 55,
	                                56, 57, 58, 59, 60, 61, -1, -1, -1, -1, -1, -1, -1, 0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12,
	                                13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, -1, -1, 26, 27, 28, 29, 30, 31, 32,
	                                33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1};
	uint8_t            *out      = (uint8_t *)malloc(out_size ? out_size : 1);
	if (out == NULL) {
		return NULL;
	}
	const char *p = src, *end = src + src_len;
	uint32_t    acc  = 0;
	int         bits = 0;
	for (size_t i = 0; i < out_size; i++) {
		while (bits < 8) {
			if (p >= end) {
				free(out);
				return NULL;
			}
			unsigned char ch = (unsigned char)*p++;
			if (ch >= 128 || lut[ch] < 0) {
				if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
					continue;
				}
				free(out);
				return NULL;
			}
			acc = (acc << 6) | (uint32_t)lut[ch];
			bits += 6;
		}
		bits -= 8;
		out[i] = (uint8_t)(acc >> bits);
	}
	return out;
}

static bool gltf_load_file_uri(const char *gltf_path, const char *uri, size_t uri_len, gltf_buf_t *dst) {
	char  *u = jp_unescape(uri, uri_len);
	size_t w = 0, ul = strlen(u);
	for (size_t r = 0; r < ul; r++) {
		int v = (u[r] == '%' && r + 2 < ul) ? jp_hex(u + r + 1, 2) : -1;
		if (v >= 0) {
			u[w++] = (char)v;
			r += 2;
		}
		else {
			u[w++] = u[r];
		}
	}
	u[w]           = '\0';
	const char *s0 = strrchr(gltf_path, '/'), *s1 = strrchr(gltf_path, '\\');
	const char *sl   = s0 ? (s1 && s1 > s0 ? s1 : s0) : s1;
	size_t      pref = sl ? (size_t)(sl - gltf_path + 1) : 0;
	char       *full = (char *)malloc(pref + w + 1);
	if (pref > 0) {
		memcpy(full, gltf_path, pref);
	}
	memcpy(full + pref, u, w + 1);
	free(u);

	buffer_t *mapped = iron_file_map(full);
	if (mapped != NULL) {
		free(full);
		if (mapped->length < dst->size) {
			iron_file_unmap(mapped);
			return false;
		}
		dst->mapped = mapped;
		dst->data   = mapped->buffer;
		return true;
	}

	FILE *f = fopen(full, "rb");
	free(full);
	if (f == NULL) {
		return false;
	}
	size_t   size = dst->size;
	uint8_t *data = (uint8_t *)malloc(size ? size : 1);
	size_t   got  = 0;
	if (data != NULL) {
		while (got < size) {
			size_t rem   = size - got;
			size_t chunk = rem > 0x40000000u ? 0x40000000u : rem;
			size_t n     = fread(data + got, 1, chunk, f);
			if (n == 0) {
				break;
			}
			got += n;
		}
	}
	fclose(f);
	if (got != size) {
		free(data);
		return false;
	}
	dst->data  = data;
	dst->owned = true;
	return true;
}

static uint32_t gltf_u32(const void *p) {
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

static bool gltf_parse(gltf_t *g, const char *buf, size_t size, const char *path) {
	memset(g, 0, sizeof(*g));
	const char *json = buf;
	size_t      jlen = size;
	if (size >= 12 && gltf_u32(buf) == 0x46546C67u) { // "glTF" GLB
		if (gltf_u32(buf + 4) != 2 || gltf_u32(buf + 8) > size || 20 > size) {
			return false;
		}
		uint32_t clen = gltf_u32(buf + 12);
		if (gltf_u32(buf + 16) != 0x4E4F534Au || 20 + (size_t)clen > size) { // "JSON"
			return false;
		}
		json       = buf + 20;
		jlen       = clen;
		size_t off = 20 + (size_t)clen;
		if (off + 8 <= size && gltf_u32(buf + off + 4) == 0x004E4942u) { // "BIN\0"
			uint32_t blen = gltf_u32(buf + off);
			if (off + 8 + (size_t)blen <= size) {
				g->has_bin    = true;
				g->bin_offset = off + 8;
				g->bin_size   = blen;
			}
		}
	}
	if (!gltf_parse_json(g, json, jlen)) {
		gltf_free(g);
		return false;
	}
	if (g->buffers_count > 0 && g->buffers[0].uri == NULL && g->has_bin && g->bin_size >= g->buffers[0].size) {
		g->buffers[0].data   = (uint8_t *)buf + g->bin_offset;
		g->buffers[0].is_glb = true;
	}
	for (int i = 0; i < g->buffers_count; i++) {
		gltf_buf_t *b = &g->buffers[i];
		if (b->data != NULL || b->uri == NULL) {
			continue;
		}
		if (b->uri_len >= 5 && memcmp(b->uri, "data:", 5) == 0) {
			const char *c = (const char *)memchr(b->uri, ',', b->uri_len);
			if (c != NULL && c - b->uri >= 7 && memcmp(c - 7, ";base64", 7) == 0) {
				b->data  = gltf_decode_base64(c + 1, b->uri_len - (size_t)(c + 1 - b->uri), b->size);
				b->owned = (b->data != NULL);
			}
		}
		else if (path != NULL) {
			bool scheme = false;
			for (size_t k = 0; k + 2 < b->uri_len; k++) {
				if (b->uri[k] == ':' && b->uri[k + 1] == '/' && b->uri[k + 2] == '/') {
					scheme = true;
					break;
				}
			}
			if (!scheme) {
				gltf_load_file_uri(path, b->uri, b->uri_len, b);
			}
		}
	}
	return true;
}

// Fast bulk accessor readers

static size_t gltf_csize(int ct) {
	return (ct == 5120 || ct == 5121) ? 1 : (ct == 5122 || ct == 5123) ? 2 : (ct == 5125 || ct == 5126) ? 4 : 0;
}

// Returns -1 on invalid accessor, 0 on zero-filled (no bufferView), 1 on valid data pointer
static int gltf_acc_prep(const gltf_t *g, int acc_idx, size_t start, size_t count, int min_comp, const gltf_acc_t **out_a, const uint8_t **out_p, size_t *st,
                         size_t *cs) {
	if (acc_idx < 0 || acc_idx >= g->accessors_count) {
		return -1;
	}
	const gltf_acc_t *a = &g->accessors[acc_idx];
	if (min_comp > a->num_comp || start + count > a->count) {
		return -1;
	}
	*out_a = a;
	if (count == 0 || a->view == -1) {
		return 0;
	}
	size_t csz = gltf_csize(a->comp_type);
	if (csz == 0 || a->num_comp <= 0 || a->view < 0 || a->view >= g->views_count) {
		return -1;
	}
	const gltf_view_t *v = &g->views[a->view];
	if (v->buffer < 0 || v->buffer >= g->buffers_count || g->buffers[v->buffer].data == NULL) {
		return -1;
	}
	const gltf_buf_t *b  = &g->buffers[v->buffer];
	size_t            es = (size_t)a->num_comp * csz;
	size_t            sr = v->stride ? v->stride : es;
	size_t            of = v->offset + a->offset;
	if (of > b->size || (a->count - 1) * sr + es > b->size - of) {
		return -1;
	}
	*out_p = b->data + of + start * sr;
	*st    = sr;
	*cs    = csz;
	return 1;
}

static float gltf_comp_f32(const uint8_t *p, int ct, bool norm) {
	if (ct == 5126) {
		float v;
		memcpy(&v, p, 4);
		return v;
	}
	if (ct == 5120) {
		float v = (float)(*(const int8_t *)p);
		return norm ? fmaxf(v * (1.0f / 127.0f), -1.0f) : v;
	}
	if (ct == 5121) {
		return norm ? (float)(*p) * (1.0f / 255.0f) : (float)(*p);
	}
	if (ct == 5122) {
		int16_t r;
		memcpy(&r, p, 2);
		return norm ? fmaxf((float)r * (1.0f / 32767.0f), -1.0f) : (float)r;
	}
	if (ct == 5123) {
		uint16_t r;
		memcpy(&r, p, 2);
		return norm ? (float)r * (1.0f / 65535.0f) : (float)r;
	}
	return ct == 5125 ? (float)gltf_u32(p) : 0.0f;
}

static bool gltf_read_floats(const gltf_t *g, int acc_idx, size_t start, size_t count, float *out, int ncomp) {
	const gltf_acc_t *a;
	const uint8_t    *p;
	size_t            st, cs;
	int               rc = gltf_acc_prep(g, acc_idx, start, count, ncomp, &a, &p, &st, &cs);
	if (rc <= 0) {
		if (rc == 0 && count > 0) {
			memset(out, 0, count * (size_t)ncomp * sizeof(float));
		}
		return rc == 0;
	}
	if (a->comp_type == 5126) {
		if (st == (size_t)ncomp * 4) {
			memcpy(out, p, count * (size_t)ncomp * 4);
		}
		else {
			for (size_t i = 0; i < count; i++, p += st) {
				memcpy(out + i * (size_t)ncomp, p, (size_t)ncomp * 4);
			}
		}
		return true;
	}
	for (size_t i = 0; i < count; i++, p += st) {
		for (int k = 0; k < ncomp; k++) {
			out[i * (size_t)ncomp + k] = gltf_comp_f32(p + (size_t)k * cs, a->comp_type, a->normalized);
		}
	}
	return true;
}

static bool gltf_read_indices(const gltf_t *g, int acc_idx, uint32_t *out, uint32_t base_vtx) {
	if (acc_idx < 0 || acc_idx >= g->accessors_count) {
		return false;
	}
	size_t            n = g->accessors[acc_idx].count;
	const gltf_acc_t *a;
	const uint8_t    *p;
	size_t            st, cs;
	int               rc = gltf_acc_prep(g, acc_idx, 0, n, 1, &a, &p, &st, &cs);
	if (rc <= 0) {
		if (rc == 0) {
			for (size_t i = 0; i < n; i++) {
				out[i] = base_vtx;
			}
		}
		return rc == 0;
	}
	if (a->comp_type == 5125) {
		if (st == 4 && base_vtx == 0) {
			memcpy(out, p, n * 4);
		}
		else {
			for (size_t i = 0; i < n; i++, p += st) {
				out[i] = gltf_u32(p) + base_vtx;
			}
		}
	}
	else if (a->comp_type == 5123) {
		for (size_t i = 0; i < n; i++, p += st) {
			uint16_t v;
			memcpy(&v, p, 2);
			out[i] = (uint32_t)v + base_vtx;
		}
	}
	else if (a->comp_type == 5121) {
		for (size_t i = 0; i < n; i++, p += st) {
			out[i] = (uint32_t)*p + base_vtx;
		}
	}
	else {
		for (size_t i = 0; i < n; i++, p += st) {
			out[i] = (uint32_t)gltf_comp_f32(p, a->comp_type, false) + base_vtx;
		}
	}
	return true;
}

static bool gltf_read_joints(const gltf_t *g, int acc_idx, uint16_t *out) {
	if (acc_idx < 0 || acc_idx >= g->accessors_count) {
		return false;
	}
	size_t            n = g->accessors[acc_idx].count;
	const gltf_acc_t *a;
	const uint8_t    *p;
	size_t            st, cs;
	int               rc = gltf_acc_prep(g, acc_idx, 0, n, 4, &a, &p, &st, &cs);
	if (rc <= 0) {
		if (rc == 0 && n > 0) {
			memset(out, 0, n * 4 * sizeof(uint16_t));
		}
		return rc == 0;
	}
	if (a->comp_type == 5123) {
		if (st == 8) {
			memcpy(out, p, n * 8);
		}
		else {
			for (size_t i = 0; i < n; i++, p += st) {
				memcpy(out + i * 4, p, 8);
			}
		}
	}
	else if (a->comp_type == 5121) {
		for (size_t i = 0; i < n; i++, p += st) {
			out[i * 4 + 0] = p[0];
			out[i * 4 + 1] = p[1];
			out[i * 4 + 2] = p[2];
			out[i * 4 + 3] = p[3];
		}
	}
	else {
		for (size_t i = 0; i < n; i++, p += st) {
			for (int k = 0; k < 4; k++) {
				out[i * 4 + k] = (uint16_t)gltf_comp_f32(p + (size_t)k * cs, a->comp_type, false);
			}
		}
	}
	return true;
}

// Node transforms (column-major 4x4)

static void gltf_node_local(const gltf_node_t *n, float *m) {
	if (n->has_mat) {
		memcpy(m, n->mat, 16 * sizeof(float));
		return;
	}
	float qx = n->rot[0], qy = n->rot[1], qz = n->rot[2], qw = n->rot[3];
	float sx = n->scale[0], sy = n->scale[1], sz = n->scale[2];
	m[0]  = (1.0f - 2.0f * (qy * qy + qz * qz)) * sx;
	m[1]  = (2.0f * (qx * qy + qz * qw)) * sx;
	m[2]  = (2.0f * (qx * qz - qy * qw)) * sx;
	m[3]  = 0.0f;
	m[4]  = (2.0f * (qx * qy - qz * qw)) * sy;
	m[5]  = (1.0f - 2.0f * (qx * qx + qz * qz)) * sy;
	m[6]  = (2.0f * (qy * qz + qx * qw)) * sy;
	m[7]  = 0.0f;
	m[8]  = (2.0f * (qx * qz + qy * qw)) * sz;
	m[9]  = (2.0f * (qy * qz - qx * qw)) * sz;
	m[10] = (1.0f - 2.0f * (qx * qx + qy * qy)) * sz;
	m[11] = 0.0f;
	m[12] = n->trans[0];
	m[13] = n->trans[1];
	m[14] = n->trans[2];
	m[15] = 1.0f;
}

static void gltf_node_world(const gltf_t *g, int idx, float *m) {
	gltf_node_local(&g->nodes[idx], m);
	int p = g->nodes[idx].parent;
	for (int depth = 0; p >= 0 && p < g->nodes_count && depth < g->nodes_count; depth++) {
		float pm[16];
		gltf_node_local(&g->nodes[p], pm);
		for (int c = 0; c < 4; c++) {
			float l0 = m[c * 4 + 0], l1 = m[c * 4 + 1], l2 = m[c * 4 + 2];
			m[c * 4 + 0] = l0 * pm[0] + l1 * pm[4] + l2 * pm[8];
			m[c * 4 + 1] = l0 * pm[1] + l1 * pm[5] + l2 * pm[9];
			m[c * 4 + 2] = l0 * pm[2] + l1 * pm[6] + l2 * pm[10];
		}
		m[12] += pm[12];
		m[13] += pm[13];
		m[14] += pm[14];
		p = g->nodes[p].parent;
	}
}

// ArmorPaint mesh import

static gltf_t *active_gltf      = NULL;
static size_t  active_gltf_size = 0;
static int     current_node     = 0;

static bool gltf_node_has_mesh(const gltf_t *g, int idx) {
	int mi = g->nodes[idx].mesh;
	if (mi < 0 || mi >= g->meshes_count) {
		return false;
	}
	const gltf_mesh_t *mesh = &g->meshes[mi];
	for (int i = 0; i < mesh->prims_count; i++) {
		int pi = mesh->prims[i].pos;
		if (pi >= 0 && pi < g->accessors_count && g->accessors[pi].count > 0) {
			return true;
		}
	}
	return false;
}

static void io_gltf_parse_mesh(raw_mesh_t *raw, const gltf_t *g, const gltf_mesh_t *mesh, const float *m) {
	size_t total_v = 0, total_i = 0;
	bool   all_nor = true, any_tex = false;
	for (int i = 0; i < mesh->prims_count; i++) {
		const gltf_prim_t *p = &mesh->prims[i];
		if (p->pos < 0 || p->pos >= g->accessors_count || g->accessors[p->pos].count == 0) {
			continue;
		}
		size_t vc = g->accessors[p->pos].count;
		total_v += vc;
		total_i += (p->indices >= 0 && p->indices < g->accessors_count) ? g->accessors[p->indices].count : vc;
		if (p->nor < 0 || p->nor >= g->accessors_count || g->accessors[p->nor].count < vc) {
			all_nor = false;
		}
		if (p->tex >= 0 && p->tex < g->accessors_count && g->accessors[p->tex].count >= vc) {
			any_tex = true;
		}
	}
	if (total_v == 0 || total_i == 0) {
		return;
	}

	uint32_t *inda   = (uint32_t *)malloc(sizeof(uint32_t) * total_i);
	float    *posa32 = (float *)malloc(sizeof(float) * total_v * 3);
	float    *nora32 = all_nor ? (float *)malloc(sizeof(float) * total_v * 3) : NULL;
	float    *texa32 = any_tex ? (float *)calloc(total_v * 2, sizeof(float)) : NULL;

	size_t voff = 0, ioff = 0;
	for (int i = 0; i < mesh->prims_count; i++) {
		const gltf_prim_t *p = &mesh->prims[i];
		if (p->pos < 0 || p->pos >= g->accessors_count || g->accessors[p->pos].count == 0) {
			continue;
		}
		size_t vc = g->accessors[p->pos].count;
		size_t ic = (p->indices >= 0 && p->indices < g->accessors_count) ? g->accessors[p->indices].count : vc;
		if (!gltf_read_floats(g, p->pos, 0, vc, posa32 + voff * 3, 3)) {
			memset(posa32 + voff * 3, 0, vc * 3 * sizeof(float));
		}
		if (nora32 != NULL && !gltf_read_floats(g, p->nor, 0, vc, nora32 + voff * 3, 3)) {
			memset(nora32 + voff * 3, 0, vc * 3 * sizeof(float));
		}
		if (texa32 != NULL && p->tex >= 0 && p->tex < g->accessors_count && g->accessors[p->tex].count >= vc) {
			gltf_read_floats(g, p->tex, 0, vc, texa32 + voff * 2, 2);
		}
		if (p->indices >= 0 && p->indices < g->accessors_count) {
			if (!gltf_read_indices(g, p->indices, inda + ioff, (uint32_t)voff)) {
				memset(inda + ioff, 0, ic * sizeof(uint32_t));
			}
		}
		else {
			for (size_t k = 0; k < ic; k++) {
				inda[ioff + k] = (uint32_t)(voff + k);
			}
		}
		voff += vc;
		ioff += ic;
	}

	int   vc = (int)total_v, ic = (int)total_i;
	float nc0[3] = {m[5] * m[10] - m[6] * m[9], m[6] * m[8] - m[4] * m[10], m[4] * m[9] - m[5] * m[8]};
	float nc1[3] = {m[9] * m[2] - m[10] * m[1], m[10] * m[0] - m[8] * m[2], m[8] * m[1] - m[9] * m[0]};
	float nc2[3] = {m[1] * m[6] - m[2] * m[5], m[2] * m[4] - m[0] * m[6], m[0] * m[5] - m[1] * m[4]};
	float det    = m[0] * nc0[0] + m[1] * nc0[1] + m[2] * nc0[2];
	if (det < 0.0f) {
		for (int k = 0; k < 3; k++) {
			nc0[k] = -nc0[k];
			nc1[k] = -nc1[k];
			nc2[k] = -nc2[k];
		}
		for (int i = 0; i + 2 < ic; i += 3) {
			uint32_t t  = inda[i + 1];
			inda[i + 1] = inda[i + 2];
			inda[i + 2] = t;
		}
	}
	else if (fabsf(det) < 1e-12f) {
		memcpy(nc0, m, 12);
		memcpy(nc1, m + 4, 12);
		memcpy(nc2, m + 8, 12);
	}

	// Transform in glTF Y-up, then convert Y-up -> Z-up: (x, y, z) -> (x, -z, y)
	float hx = 0.0f, hy = 0.0f, hz = 0.0f;
	for (int i = 0; i < vc; i++) {
		float x = posa32[i * 3 + 0], y = posa32[i * 3 + 1], z = posa32[i * 3 + 2];
		float wx          = m[0] * x + m[4] * y + m[8] * z + m[12];
		float wy          = m[1] * x + m[5] * y + m[9] * z + m[13];
		float wz          = m[2] * x + m[6] * y + m[10] * z + m[14];
		posa32[i * 3 + 0] = wx;
		posa32[i * 3 + 1] = -wz;
		posa32[i * 3 + 2] = wy;
		if (hx < fabsf(wx))
			hx = fabsf(wx);
		if (hy < fabsf(wz))
			hy = fabsf(wz);
		if (hz < fabsf(wy))
			hz = fabsf(wy);
	}
	float  sp   = fmaxf(hx, fmaxf(hy, hz));
	float  inv  = 32767.0f / (sp > 0.0f ? sp : (sp = 1.0f));
	short *posa = (short *)malloc(sizeof(short) * (size_t)vc * 4);
	for (int i = 0; i < vc; i++) {
		posa[i * 4 + 0] = (short)(posa32[i * 3 + 0] * inv);
		posa[i * 4 + 1] = (short)(posa32[i * 3 + 1] * inv);
		posa[i * 4 + 2] = (short)(posa32[i * 3 + 2] * inv);
		posa[i * 4 + 3] = 0;
	}

	short *nora = (short *)calloc((size_t)vc * 2, sizeof(short));
	if (nora32 != NULL) {
		for (int i = 0; i < vc; i++) {
			float x = nora32[i * 3 + 0], y = nora32[i * 3 + 1], z = nora32[i * 3 + 2];
			float tx        = nc0[0] * x + nc1[0] * y + nc2[0] * z;
			float ty        = nc0[1] * x + nc1[1] * y + nc2[1] * z;
			float tz        = nc0[2] * x + nc1[2] * y + nc2[2] * z;
			float l         = sqrtf(tx * tx + ty * ty + tz * tz);
			float il        = l > 1e-6f ? (32767.0f / l) : 0.0f;
			nora[i * 2 + 0] = (short)(tx * il);
			nora[i * 2 + 1] = (short)(-tz * il);
			posa[i * 4 + 3] = (short)(ty * il);
		}
		free(nora32);
	}
	else {
		for (int i = 0; i < ic / 3; i++) {
			uint32_t i1 = inda[i * 3], i2 = inda[i * 3 + 1], i3 = inda[i * 3 + 2];
			if (i1 >= (uint32_t)vc || i2 >= (uint32_t)vc || i3 >= (uint32_t)vc) {
				continue;
			}
			float cbx = posa32[i3 * 3] - posa32[i2 * 3], cby = posa32[i3 * 3 + 1] - posa32[i2 * 3 + 1], cbz = posa32[i3 * 3 + 2] - posa32[i2 * 3 + 2];
			float abx = posa32[i1 * 3] - posa32[i2 * 3], aby = posa32[i1 * 3 + 1] - posa32[i2 * 3 + 1], abz = posa32[i1 * 3 + 2] - posa32[i2 * 3 + 2];
			float nx = cby * abz - cbz * aby, ny = cbz * abx - cbx * abz, nz = cbx * aby - cby * abx;
			float l  = sqrtf(nx * nx + ny * ny + nz * nz);
			float il = l > 0.0f ? (32767.0f / l) : 0.0f;
			short sx = (short)(nx * il), sy = (short)(ny * il), sz = (short)(nz * il);
			nora[i1 * 2] = nora[i2 * 2] = nora[i3 * 2] = sx;
			nora[i1 * 2 + 1] = nora[i2 * 2 + 1] = nora[i3 * 2 + 1] = sy;
			posa[i1 * 4 + 3] = posa[i2 * 4 + 3] = posa[i3 * 4 + 3] = sz;
		}
	}
	free(posa32);

	raw->posa         = (i16_array_t *)malloc(sizeof(i16_array_t));
	raw->posa->buffer = posa;
	raw->posa->length = raw->posa->capacity = vc * 4;
	raw->nora                               = (i16_array_t *)malloc(sizeof(i16_array_t));
	raw->nora->buffer                       = nora;
	raw->nora->length = raw->nora->capacity = vc * 2;
	if (texa32 != NULL) {
		short *texa = (short *)malloc(sizeof(short) * (size_t)vc * 2);
		for (int i = 0; i < vc * 2; i++) {
			texa[i] = (short)(texa32[i] * 32767.0f);
		}
		free(texa32);
		raw->texa         = (i16_array_t *)malloc(sizeof(i16_array_t));
		raw->texa->buffer = texa;
		raw->texa->length = raw->texa->capacity = vc * 2;
	}
	raw->inda         = (u32_array_t *)malloc(sizeof(u32_array_t));
	raw->inda->buffer = inda;
	raw->inda->length = raw->inda->capacity = ic;
	raw->scale_pos                          = sp;
	raw->scale_tex                          = 1.0f;
}

void *io_gltf_parse(char *buf, size_t size, const char *path) {
	if (active_gltf != NULL && active_gltf_size != size) {
		gltf_free(active_gltf);
		free(active_gltf);
		active_gltf  = NULL;
		current_node = 0;
	}
	if (active_gltf == NULL) {
		active_gltf = (gltf_t *)calloc(1, sizeof(gltf_t));
		if (!gltf_parse(active_gltf, buf, size, path)) {
			free(active_gltf);
			active_gltf = NULL;
			return NULL;
		}
		active_gltf_size = size;
		current_node     = 0;
	}
	else if (active_gltf->has_bin && active_gltf->buffers_count > 0 && active_gltf->buffers[0].is_glb) {
		active_gltf->buffers[0].data = (uint8_t *)buf + active_gltf->bin_offset;
	}

	gltf_t     *g   = active_gltf;
	raw_mesh_t *raw = (raw_mesh_t *)calloc(1, sizeof(raw_mesh_t));
	for (; current_node < g->nodes_count; current_node++) {
		if (gltf_node_has_mesh(g, current_node)) {
			gltf_node_t *n    = &g->nodes[current_node];
			gltf_mesh_t *mesh = &g->meshes[n->mesh];
			const char  *name = n->name ? n->name : (mesh->name ? mesh->name : "mesh");
			raw->name         = (char *)malloc(strlen(name) + 1);
			strcpy(raw->name, name);
			float m[16];
			gltf_node_world(g, current_node, m);
			io_gltf_parse_mesh(raw, g, mesh, m);
			break;
		}
	}

	current_node++;
	bool has_next = false;
	for (int i = current_node; i < g->nodes_count; i++) {
		if (gltf_node_has_mesh(g, i)) {
			has_next = true;
			break;
		}
	}
	if (!has_next) {
		gltf_free(active_gltf);
		free(active_gltf);
		active_gltf  = NULL;
		current_node = 0;
	}
	if (raw->posa == NULL) {
		free(raw->name);
		free(raw);
		return NULL;
	}
	raw->has_next = has_next;
	return raw;
}

// Embedded images of the first material: base color, normal, occlusion-roughness-metallic

gpu_texture_t *gpu_create_texture_from_encoded_bytes(buffer_t *data, char *format);

static int gltf_tex_img(const gltf_t *g, int ti) {
	return (ti >= 0 && ti < g->textures_count && g->textures[ti] >= 0 && g->textures[ti] < g->images_count) ? g->textures[ti] : -1;
}

static gpu_texture_t *io_gltf_texture(const gltf_t *g, int ti) {
	int img = gltf_tex_img(g, ti);
	if (img < 0 || g->images[img] < 0 || g->images[img] >= g->views_count) {
		return NULL;
	}
	const gltf_view_t *bv = &g->views[g->images[img]];
	if (bv->buffer < 0 || bv->buffer >= g->buffers_count) {
		return NULL;
	}
	const gltf_buf_t *bf = &g->buffers[bv->buffer];
	if (bf->data == NULL || bv->offset > bf->size || bv->size > bf->size - bv->offset) {
		return NULL;
	}
	buffer_t b = {.buffer = bf->data + bv->offset, .length = (uint32_t)bv->size};
	return gpu_create_texture_from_encoded_bytes(&b, "png");
}

any_array_t *io_gltf_parse_textures(char *buf, size_t size, const char *path) {
	gltf_t g;
	if (!gltf_parse(&g, buf, size, path)) {
		return NULL;
	}
	any_array_t *textures = NULL;
	if (g.materials_count > 0) {
		const gltf_mat_t *m      = &g.materials[0];
		int               mr_img = gltf_tex_img(&g, m->metallic_roughness);
		bool              is_orm = (mr_img >= 0 && mr_img == gltf_tex_img(&g, m->occlusion));
		textures                 = any_array_create_from_raw((void *[]){io_gltf_texture(&g, m->base_color), io_gltf_texture(&g, m->normal),
		                                                                is_orm ? io_gltf_texture(&g, m->metallic_roughness) : NULL},
		                                                     3);
	}
	gltf_free(&g);
	return textures;
}

// Skinned glTF to skin blob

buffer_t *util_skin_blob_create(char *name, int vc, float *pos, float *nor, float *tex, int ic, uint32_t *ind, uint16_t *joints, float *weights, int jc, int fc,
                                float *mats, int *parents, float *heads, float *tails);

buffer_t *io_gltf_skin_blob(char *buf, size_t size, const char *path) {
	gltf_t g;
	if (!gltf_parse(&g, buf, size, path)) {
		return NULL;
	}
	gltf_node_t *mesh_node = NULL;
	for (int i = 0; i < g.nodes_count; i++) {
		if (g.nodes[i].mesh >= 0 && g.nodes[i].mesh < g.meshes_count && g.nodes[i].skin >= 0 && g.nodes[i].skin < g.skins_count) {
			mesh_node = &g.nodes[i];
			break;
		}
	}
	if (mesh_node == NULL || g.meshes[mesh_node->mesh].prims_count == 0 || g.skins[mesh_node->skin].joints_count == 0) {
		gltf_free(&g);
		return NULL;
	}
	gltf_skin_t *skin = &g.skins[mesh_node->skin];
	gltf_prim_t *prim = &g.meshes[mesh_node->mesh].prims[0];
	if (prim->pos < 0 || prim->pos >= g.accessors_count || prim->joints < 0 || prim->joints >= g.accessors_count || prim->weights < 0 ||
	    prim->weights >= g.accessors_count) {
		gltf_free(&g);
		return NULL;
	}
	int vc = (int)g.accessors[prim->pos].count;
	if (vc <= 0) {
		gltf_free(&g);
		return NULL;
	}

	float    *pos     = (float *)calloc((size_t)vc * 3, sizeof(float));
	float    *nor     = (float *)calloc((size_t)vc * 3, sizeof(float));
	float    *tex     = (float *)calloc((size_t)vc * 2, sizeof(float));
	uint16_t *joints  = (uint16_t *)calloc((size_t)vc * 4, sizeof(uint16_t));
	float    *weights = (float *)calloc((size_t)vc * 4, sizeof(float));
	gltf_read_floats(&g, prim->pos, 0, (size_t)vc, pos, 3);
	bool has_nor = (prim->nor >= 0 && prim->nor < g.accessors_count && gltf_read_floats(&g, prim->nor, 0, (size_t)vc, nor, 3));
	if (prim->tex >= 0 && prim->tex < g.accessors_count) {
		gltf_read_floats(&g, prim->tex, 0, (size_t)vc, tex, 2);
	}
	gltf_read_joints(&g, prim->joints, joints);
	gltf_read_floats(&g, prim->weights, 0, (size_t)vc, weights, 4);

	// Y-up to Z-up: (x, y, z) -> (x, -z, y)
	for (int i = 0; i < vc; i++) {
		float py = pos[i * 3 + 1], pz = pos[i * 3 + 2];
		pos[i * 3 + 1] = -pz;
		pos[i * 3 + 2] = py;
		if (has_nor) {
			float ny = nor[i * 3 + 1], nz = nor[i * 3 + 2];
			nor[i * 3 + 1] = -nz;
			nor[i * 3 + 2] = ny;
		}
		else {
			nor[i * 3 + 2] = 1.0f;
		}
	}

	int       ic  = (prim->indices >= 0 && prim->indices < g.accessors_count) ? (int)g.accessors[prim->indices].count : vc;
	uint32_t *ind = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(ic > 0 ? ic : 1));
	if (prim->indices >= 0 && prim->indices < g.accessors_count) {
		gltf_read_indices(&g, prim->indices, ind, 0);
	}
	else {
		for (int k = 0; k < ic; k++) {
			ind[k] = (uint32_t)k;
		}
	}

	int fc = 1;
	if (g.anims_count > 0) {
		gltf_anim_t *anim = &g.anims[0];
		for (int c = 0; c < anim->channels_count; c++) {
			int si = anim->channels[c].sampler;
			int oi = (si >= 0 && si < anim->samplers_count) ? anim->samplers[si].output : -1;
			if (oi >= 0 && oi < g.accessors_count) {
				int cnt = (int)g.accessors[oi].count / (anim->samplers[si].cubic ? 3 : 1);
				if (cnt > fc) {
					fc = cnt;
				}
			}
		}
	}

	int    jc   = skin->joints_count;
	float *ibms = (float *)calloc((size_t)jc * 16, sizeof(float));
	if (!(skin->ibm >= 0 && skin->ibm < g.accessors_count && g.accessors[skin->ibm].count >= (size_t)jc &&
	      gltf_read_floats(&g, skin->ibm, 0, (size_t)jc, ibms, 16))) {
		for (int j = 0; j < jc; j++) {
			ibms[j * 16] = ibms[j * 16 + 5] = ibms[j * 16 + 10] = ibms[j * 16 + 15] = 1.0f;
		}
	}

	float *mats = (float *)malloc(sizeof(float) * 12 * (size_t)jc * (size_t)fc);
	for (int f = 0; f < fc; f++) {
		if (g.anims_count > 0) {
			gltf_anim_t *anim = &g.anims[0];
			for (int c = 0; c < anim->channels_count; c++) {
				gltf_chan_t *ch = &anim->channels[c];
				if (ch->target_node < 0 || ch->target_node >= g.nodes_count || ch->sampler < 0 || ch->sampler >= anim->samplers_count) {
					continue;
				}
				gltf_sampler_t *sp   = &anim->samplers[ch->sampler];
				size_t          kcnt = (sp->output >= 0 && sp->output < g.accessors_count) ? g.accessors[sp->output].count / (sp->cubic ? 3u : 1u) : 0;
				if (kcnt == 0) {
					continue;
				}
				size_t       fi  = (size_t)f < kcnt ? (size_t)f : kcnt - 1;
				size_t       idx = sp->cubic ? (fi * 3 + 1) : fi;
				gltf_node_t *tn  = &g.nodes[ch->target_node];
				if (ch->target_path == 1) {
					gltf_read_floats(&g, sp->output, idx, 1, tn->trans, 3);
					tn->has_mat = false;
				}
				else if (ch->target_path == 2) {
					gltf_read_floats(&g, sp->output, idx, 1, tn->rot, 4);
					tn->has_mat = false;
				}
				else if (ch->target_path == 3) {
					gltf_read_floats(&g, sp->output, idx, 1, tn->scale, 3);
					tn->has_mat = false;
				}
			}
		}
		for (int j = 0; j < jc; j++) {
			float jw[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
			if (skin->joints[j] >= 0 && skin->joints[j] < g.nodes_count) {
				gltf_node_world(&g, skin->joints[j], jw);
			}
			const float *ibm = &ibms[j * 16];
			float        sm[16];
			for (int col = 0; col < 4; col++) {
				for (int row = 0; row < 4; row++) {
					sm[col * 4 + row] =
					    jw[row] * ibm[col * 4] + jw[4 + row] * ibm[col * 4 + 1] + jw[8 + row] * ibm[col * 4 + 2] + jw[12 + row] * ibm[col * 4 + 3];
				}
			}
			static const int   src[3] = {0, 2, 1};
			static const float sgn[3] = {1.0f, -1.0f, 1.0f};
			float             *m      = &mats[((size_t)f * (size_t)jc + (size_t)j) * 12];
			for (int r = 0; r < 3; r++) {
				for (int c = 0; c < 3; c++) {
					m[r * 4 + c] = sgn[r] * sgn[c] * sm[src[c] * 4 + src[r]];
				}
				m[r * 4 + 3] = sgn[r] * sm[12 + src[r]];
			}
		}
	}

	buffer_t *blob = util_skin_blob_create(mesh_node->name ? mesh_node->name : "", vc, pos, nor, tex, ic, ind, joints, weights, jc, fc, mats, NULL, NULL, NULL);
	free(pos);
	free(nor);
	free(tex);
	free(joints);
	free(weights);
	free(ind);
	free(ibms);
	free(mats);
	gltf_free(&g);
	return blob;
}

// GLB export

typedef struct {
	char  *buf;
	size_t len, cap;
} json_buf_t;

static void json_buf_append(json_buf_t *j, const char *fmt, ...) {
	char    tmp[1024];
	va_list ap;
	va_start(ap, fmt);
	int tl = vsnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);
	while (j->len + (size_t)tl + 1 > j->cap) {
		j->cap *= 2;
		j->buf = (char *)realloc(j->buf, j->cap);
	}
	memcpy(j->buf + j->len, tmp, (size_t)tl);
	j->len += (size_t)tl;
}

static void bin_push(uint8_t **b, size_t *len, size_t *cap, const void *src, size_t n) {
	while (*len + n > *cap) {
		*cap *= 2;
		*b = (uint8_t *)realloc(*b, *cap);
	}
	memcpy(*b + *len, src, n);
	*len += n;
}

void export_glb_run(char *path, any_array_t *paint_objects, any_array_t *textures) {
	int       n       = (int)paint_objects->length;
	int       nt      = textures != NULL ? (int)textures->length : 0;
	int      *vcs     = (int *)malloc((size_t)n * sizeof(int));
	int      *ics     = (int *)malloc((size_t)n * sizeof(int));
	uint32_t *pos_off = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
	uint32_t *nor_off = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
	uint32_t *tex_off = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
	uint32_t *idx_off = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
	float    *pmins   = (float *)malloc((size_t)n * 3 * sizeof(float));
	float    *pmaxs   = (float *)malloc((size_t)n * 3 * sizeof(float));

	size_t   bin_cap = 64 * 1024, bin_len = 0;
	uint8_t *bin = (uint8_t *)malloc(bin_cap);

	for (int oi = 0; oi < n; oi++) {
		mesh_object_t *p    = (mesh_object_t *)paint_objects->buffer[oi];
		mesh_data_t   *mesh = p->data;
		float          inv = 1.0f / 32767.0f, sc = mesh->scale_pos * inv;
		i16_array_t   *posa = mesh->vertex_arrays->buffer[0]->values;
		i16_array_t   *nora = mesh->vertex_arrays->buffer[1]->values;
		i16_array_t   *texa = mesh->vertex_arrays->buffer[2]->values;
		u32_array_t   *inda = mesh->index_array;
		int            vc = (int)(posa->length / 4), ic = (int)inda->length;
		vcs[oi] = vc;
		ics[oi] = ic;

		pos_off[oi]       = (uint32_t)bin_len;
		pmins[oi * 3 + 0] = pmins[oi * 3 + 1] = pmins[oi * 3 + 2] = 1e30f;
		pmaxs[oi * 3 + 0] = pmaxs[oi * 3 + 1] = pmaxs[oi * 3 + 2] = -1e30f;
		for (int i = 0; i < vc; i++) {
			float v[3] = {posa->buffer[i * 4] * sc, posa->buffer[i * 4 + 2] * sc, -posa->buffer[i * 4 + 1] * sc};
			for (int k = 0; k < 3; k++) {
				if (v[k] < pmins[oi * 3 + k])
					pmins[oi * 3 + k] = v[k];
				if (v[k] > pmaxs[oi * 3 + k])
					pmaxs[oi * 3 + k] = v[k];
			}
			bin_push(&bin, &bin_len, &bin_cap, v, 12);
		}
		nor_off[oi] = (uint32_t)bin_len;
		for (int i = 0; i < vc; i++) {
			float v[3] = {nora->buffer[i * 2] * inv, posa->buffer[i * 4 + 3] * inv, -nora->buffer[i * 2 + 1] * inv};
			bin_push(&bin, &bin_len, &bin_cap, v, 12);
		}
		tex_off[oi] = (uint32_t)bin_len;
		for (int i = 0; i < vc; i++) {
			float uv[2] = {texa->buffer[i * 2] * inv, texa->buffer[i * 2 + 1] * inv};
			bin_push(&bin, &bin_len, &bin_cap, uv, 8);
		}
		idx_off[oi] = (uint32_t)bin_len;
		bin_push(&bin, &bin_len, &bin_cap, inda->buffer, (size_t)ic * 4);
	}

	uint32_t img_off[3];
	uint8_t  zero = 0;
	for (int i = 0; i < nt; i++) {
		buffer_t *b = (buffer_t *)textures->buffer[i];
		while (bin_len % 4 != 0) {
			bin_push(&bin, &bin_len, &bin_cap, &zero, 1);
		}
		img_off[i] = (uint32_t)bin_len;
		bin_push(&bin, &bin_len, &bin_cap, b->buffer, b->length);
	}
	while (bin_len % 4 != 0) {
		bin_push(&bin, &bin_len, &bin_cap, &zero, 1);
	}

	json_buf_t j = {(char *)malloc(4096), 0, 4096};
	json_buf_append(&j, "{\"asset\":{\"generator\":\"ArmorPaint\",\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"name\":\"Scene\",\"nodes\":[");
	for (int i = 0; i < n; i++) {
		json_buf_append(&j, "%s%d", i ? "," : "", i);
	}
	json_buf_append(&j, "]}],\"nodes\":[");
	for (int i = 0; i < n; i++) {
		mesh_object_t *p = (mesh_object_t *)paint_objects->buffer[i];
		json_buf_append(&j, "%s{\"mesh\":%d,\"name\":\"%s\"}", i ? "," : "", i, p->base->name);
	}
	json_buf_append(&j, "],\"meshes\":[");
	for (int i = 0; i < n; i++) {
		mesh_object_t *p = (mesh_object_t *)paint_objects->buffer[i];
		int            b = i * 4;
		json_buf_append(&j, "%s{\"name\":\"%s\",\"primitives\":[{\"attributes\":{\"POSITION\":%d,\"NORMAL\":%d,\"TEXCOORD_0\":%d},\"indices\":%d%s}]}",
		                i ? "," : "", p->base->name, b, b + 1, b + 2, b + 3, nt == 3 ? ",\"material\":0" : "");
	}
	json_buf_append(&j, "],\"accessors\":[");
	for (int i = 0; i < n; i++) {
		int bv = i * 4, vc = vcs[i], ic = ics[i];
		json_buf_append(&j,
		                "%s{\"bufferView\":%d,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\",\"min\":[%.7g,%.7g,%.7g],\"max\":[%.7g,%.7g,%.7g]},"
		                "{\"bufferView\":%d,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\"},"
		                "{\"bufferView\":%d,\"componentType\":5126,\"count\":%d,\"type\":\"VEC2\"},"
		                "{\"bufferView\":%d,\"componentType\":5125,\"count\":%d,\"type\":\"SCALAR\"}",
		                i ? "," : "", bv, vc, pmins[i * 3], pmins[i * 3 + 1], pmins[i * 3 + 2], pmaxs[i * 3], pmaxs[i * 3 + 1], pmaxs[i * 3 + 2], bv + 1, vc,
		                bv + 2, vc, bv + 3, ic);
	}
	json_buf_append(&j, "],\"bufferViews\":[");
	for (int i = 0; i < n; i++) {
		json_buf_append(&j,
		                "%s{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u},{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u},"
		                "{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u},{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u}",
		                i ? "," : "", pos_off[i], (uint32_t)(vcs[i] * 12), nor_off[i], (uint32_t)(vcs[i] * 12), tex_off[i], (uint32_t)(vcs[i] * 8), idx_off[i],
		                (uint32_t)(ics[i] * 4));
	}
	for (int i = 0; i < nt; i++) {
		json_buf_append(&j, ",{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u}", img_off[i], ((buffer_t *)textures->buffer[i])->length);
	}
	json_buf_append(&j, "],");
	if (nt == 3) {
		int bv = n * 4;
		json_buf_append(&j,
		                "\"images\":[{\"bufferView\":%d,\"mimeType\":\"image/png\"},{\"bufferView\":%d,\"mimeType\":\"image/png\"},"
		                "{\"bufferView\":%d,\"mimeType\":\"image/png\"}],\"textures\":[{\"source\":0},{\"source\":1},{\"source\":2}],"
		                "\"materials\":[{\"name\":\"Material\",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0},"
		                "\"metallicRoughnessTexture\":{\"index\":2}},\"normalTexture\":{\"index\":1},\"occlusionTexture\":{\"index\":2}}],",
		                bv, bv + 1, bv + 2);
	}
	json_buf_append(&j, "\"buffers\":[{\"byteLength\":%u}]}", (uint32_t)bin_len);
	while (j.len % 4 != 0) {
		json_buf_append(&j, " ");
	}

	uint32_t hdr[5] = {0x46546C67u, 2u, (uint32_t)(28 + j.len + bin_len), (uint32_t)j.len, 0x4E4F534Au};
	uint32_t bhd[2] = {(uint32_t)bin_len, 0x004E4942u};
	char     out_path[4096];
	int      plen = (int)strlen(path);
	snprintf(out_path, sizeof(out_path), (plen >= 4 && strcmp(path + plen - 4, ".glb") == 0) ? "%s" : "%s.glb", path);
	FILE *f = fopen(out_path, "wb");
	if (f != NULL) {
		fwrite(hdr, 4, 5, f);
		fwrite(j.buf, 1, j.len, f);
		fwrite(bhd, 4, 2, f);
		fwrite(bin, 1, bin_len, f);
		fclose(f);
	}

	free(vcs);
	free(ics);
	free(pos_off);
	free(nor_off);
	free(tex_off);
	free(idx_off);
	free(pmins);
	free(pmaxs);
	free(bin);
	free(j.buf);
	for (int i = 0; i < nt; i++) {
		buffer_t *b = (buffer_t *)textures->buffer[i];
		free(b->buffer);
		free(b);
	}
	if (textures != NULL) {
		array_free(textures);
		free(textures);
	}
}
