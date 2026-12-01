#include "iron_array.h"
#include "iron_obj.h"
#include "iron_zip.h"
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAT_SPLIT_MAX  64
#define MAX_UDIM_TILES 100
#define MAX_UV_SETS    4
#define FBX_KTIME_SEC  46186158000.0
#define FBX_DEG2RAD    0.017453292519943295769

extern int plugins_split_by;
buffer_t *util_skin_blob_create(char *name, int vc, float *pos, float *nor, float *tex, int ic, uint32_t *ind, uint16_t *joints, float *weights, int jc, int fc,
                                float *mats, int *parents, float *heads, float *tails);
raw_mesh_t *util_skin_raw_mesh(buffer_t *blob);

enum {
	MAP_NONE = 0,
	MAP_VERT,
	MAP_POLY_VERT,
	MAP_POLY,
	MAP_ALL
};
enum {
	OBJ_NODE = 1,
	OBJ_GEOM,
	OBJ_MAT,
	OBJ_SKIN,
	OBJ_CLUSTER,
	OBJ_STACK,
	OBJ_LAYER,
	OBJ_CNODE,
	OBJ_CURVE
};
enum {
	INTERP_CONST_PREV = 0,
	INTERP_CONST_NEXT,
	INTERP_LINEAR,
	INTERP_CUBIC
};

typedef struct {
	void  *owned;  // Heap buffer (compressed binary or ASCII)
	size_t offset; // Byte offset into active file buffer (zero-copy raw binary)
	int    count;
	char   type; // 'd', 'f', 'i', 'l'
} fbx_arr_t;

typedef struct {
	fbx_arr_t data, idx;
	int       map, layer_id;
	bool      indexed;
} fbx_layer_t;

typedef struct {
	int64_t     id;
	fbx_arr_t   verts, pvi;
	fbx_layer_t normal, color, mat, uvs[MAX_UV_SETS];
	int         uv_count, skin_idx, num_tris, num_faces, max_face_verts;
} fbx_geom_t;

typedef struct {
	int64_t id;
	char   *name;
	int     parent, geom, *mats, mat_count, mat_cap, rot_order, inherit_type, anim_cn[5];
	double  lcl_t[3], lcl_r[3], lcl_s[3], pre_r[3], post_r[3], rot_p[3], rot_o[3], scl_p[3], scl_o[3], geo_t[3], geo_r[3], geo_s[3];
	double  node_to_world[12], unscaled_to_world[12], geo_to_node[12], geo_to_world[12], inherit_scale[3];
	bool    has_geo_xform;
} fbx_node_t;

typedef struct {
	int64_t id;
	char   *name;
} fbx_mat_t;

typedef struct {
	int64_t   id;
	int       bone_node;
	fbx_arr_t indices, weights;
	double    transform[12], transform_link[12], geo_to_bone[12];
	bool      has_transform, has_link;
} fbx_cluster_t;

typedef struct {
	int64_t id;
	int    *clusters, cluster_count, cluster_cap;
} fbx_skin_t;

typedef struct {
	int64_t   id;
	fbx_arr_t times, values, flags, attrs, refs;
	int       num_keys, cursor;
	double   *kt;
	float    *kv, *ldx, *ldy, *rdx, *rdy;
	uint8_t  *interp;
	bool      baked;
} fbx_curve_t;

typedef struct {
	int64_t id;
	double  def[3];
	int     curves[3];
} fbx_cnode_t;

typedef struct {
	int64_t id;
	int    *cnodes, cnode_count, cnode_cap;
} fbx_alayer_t;

typedef struct {
	int64_t id, start, stop;
	bool    has_local, has_ref;
	int    *layers, layer_count, layer_cap;
} fbx_stack_t;

typedef struct {
	int64_t child, parent;
	char    prop[32];
} fbx_conn_t;

typedef struct {
	int64_t key;
	int     idx;
	uint8_t tag;
} fbx_id_entry_t;

typedef struct {
	const uint8_t  *src;
	size_t          src_size;
	double          fps, custom_fps;
	int             time_mode;
	fbx_geom_t     *geoms;
	int             geom_count, geom_cap;
	fbx_node_t     *nodes;
	int             node_count, node_cap;
	fbx_mat_t      *mats;
	int             mat_count, mat_cap;
	fbx_skin_t     *skins;
	int             skin_count, skin_cap;
	fbx_cluster_t  *clusters;
	int             cluster_count, cluster_cap;
	fbx_stack_t    *stacks;
	int             stack_count, stack_cap;
	fbx_alayer_t   *alayers;
	int             alayer_count, alayer_cap;
	fbx_cnode_t    *cnodes;
	int             cnode_count, cnode_cap;
	fbx_curve_t    *curves;
	int             curve_count, curve_cap;
	fbx_conn_t     *conns;
	int             conn_count, conn_cap;
	fbx_id_entry_t *id_map;
	int             id_mask, *topo_order;
} fbx_scene_t;

#define DYN_GROW(ptr, cnt, cap, T)                                  \
	do {                                                            \
		if ((cnt) >= (cap)) {                                       \
			(cap) = (cap) ? (cap) * 2 : 8;                          \
			(ptr) = (T *)realloc((ptr), sizeof(T) * (size_t)(cap)); \
		}                                                           \
	} while (0)

static inline bool s_eq(const char *s, size_t n, const char *lit) {
	return strlen(lit) == n && memcmp(s, lit, n) == 0;
}

static int64_t fnv1a_str(const char *s, size_t len) {
	uint64_t h = 14695981039346656037ULL;
	for (size_t i = 0; i < len; ++i)
		h = (h ^ (uint8_t)s[i]) * 1099511628211ULL;
	return (int64_t)(h ? h : 1);
}

static char *clean_fbx_name(const char *s, size_t len) {
	size_t st = 0, en = len;
	for (size_t i = 0; i + 1 < len; ++i) {
		if (s[i] == '\0' && s[i + 1] == '\x01') {
			en = i;
			break;
		}
		if (s[i] == ':' && s[i + 1] == ':')
			st = i + 2;
	}
	size_t n = en > st ? en - st : 0;
	char  *r = (char *)malloc(n + 1);
	if (n)
		memcpy(r, s + st, n);
	r[n] = '\0';
	return r;
}

static inline const void *arr_ptr(const fbx_scene_t *sc, const fbx_arr_t *a) {
	return a->owned ? a->owned : (const void *)(sc->src + a->offset);
}

static inline int32_t rd_i32_u(const void *p, int i) {
	int32_t v;
	memcpy(&v, (const uint8_t *)p + (size_t)i * 4, 4);
	return v;
}

static inline float rd_f32_u(const void *p, int i) {
	float v;
	memcpy(&v, (const uint8_t *)p + (size_t)i * 4, 4);
	return v;
}

static inline double rd_f64_u(const void *p, int i) {
	double v;
	memcpy(&v, (const uint8_t *)p + (size_t)i * 8, 8);
	return v;
}

static inline double arr_f(const fbx_scene_t *sc, const fbx_arr_t *a, int i) {
	const void *p = arr_ptr(sc, a);
	return a->type == 'd' ? rd_f64_u(p, i) : (double)rd_f32_u(p, i);
}

static inline int32_t arr_i(const fbx_scene_t *sc, const fbx_arr_t *a, int i) {
	return rd_i32_u(arr_ptr(sc, a), i);
}

static inline int64_t arr_l(const fbx_scene_t *sc, const fbx_arr_t *a, int i) {
	int64_t v;
	memcpy(&v, (const uint8_t *)arr_ptr(sc, a) + (size_t)i * 8, 8);
	return v;
}

static void arr_free(fbx_arr_t *a) {
	free(a->owned);
	a->owned = NULL;
	a->count = 0;
}

static void id_map_build(fbx_scene_t *sc) {
	int tot = sc->node_count + sc->geom_count + sc->mat_count + sc->skin_count + sc->cluster_count + sc->stack_count + sc->alayer_count + sc->cnode_count +
	          sc->curve_count;
	int cap = 64;
	while (cap < tot * 2 + 16)
		cap <<= 1;
	sc->id_map  = (fbx_id_entry_t *)calloc((size_t)cap, sizeof(fbx_id_entry_t));
	sc->id_mask = cap - 1;
#define ID_INS(arr, cnt, TAG)                                                                                     \
	for (int i = 0; i < (cnt); ++i) {                                                                             \
		int64_t k = (arr)[i].id;                                                                                  \
		int     s = (int)((((uint64_t)k ^ ((uint64_t)k >> 33)) * 0xff51afd7ed558ccdULL) & (uint64_t)sc->id_mask); \
		while (sc->id_map[s].tag)                                                                                 \
			s = (s + 1) & sc->id_mask;                                                                            \
		sc->id_map[s].key = k;                                                                                    \
		sc->id_map[s].idx = i;                                                                                    \
		sc->id_map[s].tag = (TAG);                                                                                \
	}
	ID_INS(sc->nodes, sc->node_count, OBJ_NODE);
	ID_INS(sc->geoms, sc->geom_count, OBJ_GEOM);
	ID_INS(sc->mats, sc->mat_count, OBJ_MAT);
	ID_INS(sc->skins, sc->skin_count, OBJ_SKIN);
	ID_INS(sc->clusters, sc->cluster_count, OBJ_CLUSTER);
	ID_INS(sc->stacks, sc->stack_count, OBJ_STACK);
	ID_INS(sc->alayers, sc->alayer_count, OBJ_LAYER);
	ID_INS(sc->cnodes, sc->cnode_count, OBJ_CNODE);
	ID_INS(sc->curves, sc->curve_count, OBJ_CURVE);
#undef ID_INS
}

static const fbx_id_entry_t *id_map_find(const fbx_scene_t *sc, int64_t k) {
	if (!sc->id_map)
		return NULL;
	int s = (int)((((uint64_t)k ^ ((uint64_t)k >> 33)) * 0xff51afd7ed558ccdULL) & (uint64_t)sc->id_mask);
	while (sc->id_map[s].tag) {
		if (sc->id_map[s].key == k)
			return &sc->id_map[s];
		s = (s + 1) & sc->id_mask;
	}
	return NULL;
}

// ---- Math ----

static void mat_id(double m[12]) {
	memset(m, 0, sizeof(double) * 12);
	m[0] = m[4] = m[8] = 1.0;
}

static void mat_mul(double out[12], const double a[12], const double b[12]) {
	double r[12];
	for (int c = 0; c < 3; ++c)
		for (int row = 0; row < 3; ++row)
			r[c * 3 + row] = a[row] * b[c * 3] + a[3 + row] * b[c * 3 + 1] + a[6 + row] * b[c * 3 + 2];
	for (int row = 0; row < 3; ++row)
		r[9 + row] = a[row] * b[9] + a[3 + row] * b[10] + a[6 + row] * b[11] + a[9 + row];
	memcpy(out, r, sizeof(r));
}

static bool mat_inv_core(double out[12], const double m[12], bool transpose_for_normals) {
	double c[9] = {
	    m[4] * m[8] - m[7] * m[5], m[7] * m[2] - m[1] * m[8], m[1] * m[5] - m[4] * m[2], m[6] * m[5] - m[3] * m[8], m[0] * m[8] - m[6] * m[2],
	    m[3] * m[2] - m[0] * m[5], m[3] * m[7] - m[6] * m[4], m[6] * m[1] - m[0] * m[7], m[0] * m[4] - m[3] * m[1],
	};
	double det = m[0] * c[0] + m[3] * c[1] + m[6] * c[2];
	if (fabs(det) <= 1e-18) {
		if (transpose_for_normals)
			memset(out, 0, sizeof(double) * 12);
		else
			mat_id(out);
		return false;
	}
	double inv = 1.0 / det, r[12];
	for (int col = 0; col < 3; ++col)
		for (int row = 0; row < 3; ++row)
			r[col * 3 + row] = (transpose_for_normals ? c[row * 3 + col] : c[col * 3 + row]) * inv;
	if (transpose_for_normals) {
		r[9] = r[10] = r[11] = 0.0;
	}
	else {
		for (int row = 0; row < 3; ++row)
			r[9 + row] = -(r[row] * m[9] + r[3 + row] * m[10] + r[6 + row] * m[11]);
	}
	memcpy(out, r, sizeof(r));
	return true;
}

static void quat_mul(double out[4], const double a[4], const double b[4]) {
	double r[4] = {
	    a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
	    a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
	    a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
	    a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
	};
	memcpy(out, r, sizeof(r));
}

static void euler_to_quat(double q[4], const double e[3], int order) {
	static const uint8_t ord[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 2, 0}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}};
	const uint8_t       *o         = ord[(order >= 0 && order < 6) ? order : 0];
	q[0] = q[1] = q[2] = 0.0;
	q[3]               = 1.0;
	for (int k = 0; k < 3; ++k) {
		int    ax    = o[k];
		double a     = e[ax] * (FBX_DEG2RAD * 0.5);
		double qa[4] = {0.0, 0.0, 0.0, cos(a)};
		qa[ax]       = sin(a);
		quat_mul(q, qa, q);
	}
}

static void quat_rot(double v[3], const double q[4]) {
	double rx = v[0], ry = v[1], rz = v[2];
	double tx = 2.0 * (q[1] * rz - q[2] * ry), ty = 2.0 * (q[2] * rx - q[0] * rz), tz = 2.0 * (q[0] * ry - q[1] * rx);
	v[0] = rx + q[3] * tx + (q[1] * tz - q[2] * ty);
	v[1] = ry + q[3] * ty + (q[2] * tx - q[0] * tz);
	v[2] = rz + q[3] * tz + (q[0] * ty - q[1] * tx);
}

static void trs_to_mat(double m[12], const double t[3], const double q[4], const double s[3]) {
	double x = q[0], y = q[1], z = q[2], w = q[3];
	double xx = x * x, yy = y * y, zz = z * z, xy = x * y, xz = x * z, yz = y * z, wx = w * x, wy = w * y, wz = w * z;
	double sx = s ? s[0] : 1.0, sy = s ? s[1] : 1.0, sz = s ? s[2] : 1.0;
	m[0]  = (1.0 - 2.0 * (yy + zz)) * sx;
	m[1]  = 2.0 * (xy + wz) * sx;
	m[2]  = 2.0 * (xz - wy) * sx;
	m[3]  = 2.0 * (xy - wz) * sy;
	m[4]  = (1.0 - 2.0 * (xx + zz)) * sy;
	m[5]  = 2.0 * (yz + wx) * sy;
	m[6]  = 2.0 * (xz + wy) * sz;
	m[7]  = 2.0 * (yz - wx) * sz;
	m[8]  = (1.0 - 2.0 * (xx + yy)) * sz;
	m[9]  = t[0];
	m[10] = t[1];
	m[11] = t[2];
}

// ---- Inflate & Shared Property Dispatch ----

static void *fbx_inflate(const uint8_t *in, size_t in_len, size_t out_len, const uint8_t *buf_end) {
	if (in_len < 2 || (in[0] & 0x0f) != 8 || out_len > (size_t)1024 * 1024 * 1024)
		return NULL;
	size_t hdr = (in[1] & 0x20) ? 6 : 2;
	if (hdr > in_len)
		return NULL;
	const uint8_t *src = in + hdr;
	size_t         sl  = in_len - hdr;
	uint8_t       *tmp = NULL;
	if (in + in_len + 16 > buf_end) {
		tmp = (uint8_t *)calloc(sl + 16, 1);
		if (!tmp)
			return NULL;
		memcpy(tmp, src, sl);
		src = tmp;
	}
	void *out = malloc(out_len + 32);
	if (!out) {
		free(tmp);
		return NULL;
	}
	int n = iron_zip_inflate(out, (int)out_len, src, (int)sl);
	free(tmp);
	if (n < 0 || (size_t)n != out_len) {
		free(out);
		return NULL;
	}
	return out;
}

static int parse_map_type(const char *s, size_t n) {
	if (s_eq(s, n, "ByVertice") || s_eq(s, n, "ByControlPoint") || s_eq(s, n, "ByVertex"))
		return MAP_VERT;
	if (s_eq(s, n, "ByPolygonVertex"))
		return MAP_POLY_VERT;
	if (s_eq(s, n, "ByPolygon"))
		return MAP_POLY;
	if (s_eq(s, n, "AllSame"))
		return MAP_ALL;
	return MAP_NONE;
}

static fbx_node_t *scene_add_node(fbx_scene_t *sc, int64_t id, char *name) {
	DYN_GROW(sc->nodes, sc->node_count, sc->node_cap, fbx_node_t);
	fbx_node_t *n = &sc->nodes[sc->node_count++];
	memset(n, 0, sizeof(*n));
	n->id           = id;
	n->name         = name;
	n->parent       = -1;
	n->geom         = -1;
	n->inherit_type = 1;
	n->lcl_s[0] = n->lcl_s[1] = n->lcl_s[2] = 1.0;
	n->geo_s[0] = n->geo_s[1] = n->geo_s[2] = 1.0;
	for (int i = 0; i < 5; ++i)
		n->anim_cn[i] = -1;
	return n;
}

static fbx_geom_t *scene_add_geom(fbx_scene_t *sc, int64_t id) {
	DYN_GROW(sc->geoms, sc->geom_count, sc->geom_cap, fbx_geom_t);
	fbx_geom_t *g = &sc->geoms[sc->geom_count++];
	memset(g, 0, sizeof(*g));
	g->id       = id;
	g->skin_idx = -1;
	return g;
}

static fbx_cluster_t *scene_add_cluster(fbx_scene_t *sc, int64_t id) {
	DYN_GROW(sc->clusters, sc->cluster_count, sc->cluster_cap, fbx_cluster_t);
	fbx_cluster_t *cl = &sc->clusters[sc->cluster_count++];
	memset(cl, 0, sizeof(*cl));
	cl->id        = id;
	cl->bone_node = -1;
	mat_id(cl->transform);
	mat_id(cl->transform_link);
	mat_id(cl->geo_to_bone);
	return cl;
}

static void apply_prop(fbx_node_t *n, fbx_stack_t *as, fbx_cnode_t *cn, fbx_scene_t *gs, const char *pn, size_t pl, double x, double y, double z, int64_t iv) {
	if (n) {
		double *dst = NULL;
		bool    geo = false;
		if (s_eq(pn, pl, "Lcl Translation"))
			dst = n->lcl_t;
		else if (s_eq(pn, pl, "Lcl Rotation"))
			dst = n->lcl_r;
		else if (s_eq(pn, pl, "Lcl Scaling"))
			dst = n->lcl_s;
		else if (s_eq(pn, pl, "PreRotation"))
			dst = n->pre_r;
		else if (s_eq(pn, pl, "PostRotation"))
			dst = n->post_r;
		else if (s_eq(pn, pl, "RotationPivot"))
			dst = n->rot_p;
		else if (s_eq(pn, pl, "RotationOffset"))
			dst = n->rot_o;
		else if (s_eq(pn, pl, "ScalingPivot"))
			dst = n->scl_p;
		else if (s_eq(pn, pl, "ScalingOffset"))
			dst = n->scl_o;
		else if (s_eq(pn, pl, "GeometricTranslation")) {
			dst = n->geo_t;
			geo = true;
		}
		else if (s_eq(pn, pl, "GeometricRotation")) {
			dst = n->geo_r;
			geo = true;
		}
		else if (s_eq(pn, pl, "GeometricScaling")) {
			dst = n->geo_s;
			geo = true;
		}
		else if (s_eq(pn, pl, "RotationOrder"))
			n->rot_order = (int)iv;
		else if (s_eq(pn, pl, "InheritType"))
			n->inherit_type = (int)iv;
		if (dst) {
			dst[0] = x;
			dst[1] = y;
			dst[2] = z;
			if (geo)
				n->has_geo_xform = true;
		}
	}
	else if (as) {
		if (s_eq(pn, pl, "LocalStart")) {
			as->start     = iv;
			as->has_local = true;
		}
		else if (s_eq(pn, pl, "LocalStop")) {
			as->stop      = iv;
			as->has_local = true;
		}
		else if (!as->has_local && s_eq(pn, pl, "ReferenceStart")) {
			as->start   = iv;
			as->has_ref = true;
		}
		else if (!as->has_local && s_eq(pn, pl, "ReferenceStop")) {
			as->stop    = iv;
			as->has_ref = true;
		}
	}
	else if (cn && pl == 3 && pn[0] == 'd' && pn[1] == '|') {
		if (pn[2] == 'X')
			cn->def[0] = x;
		else if (pn[2] == 'Y')
			cn->def[1] = x;
		else if (pn[2] == 'Z')
			cn->def[2] = x;
	}
	else if (gs) {
		if (s_eq(pn, pl, "TimeMode"))
			gs->time_mode = (int)iv;
		else if (s_eq(pn, pl, "CustomFrameRate"))
			gs->custom_fps = x;
	}
}

static void read_mat16(const fbx_scene_t *sc, const fbx_arr_t *a, double out[12], bool *nz) {
	if (a->count < 16)
		return;
	bool any = false;
	for (int c = 0; c < 4; ++c)
		for (int row = 0; row < 3; ++row) {
			double v         = arr_f(sc, a, c * 4 + row);
			out[c * 3 + row] = v;
			if (v != 0.0)
				any = true;
		}
	if (nz)
		*nz = any;
}

// ---- Binary FBX Reader (v7.1..v7.7+, 32-bit & 64-bit offsets) ----

typedef struct {
	const uint8_t *buf;
	size_t         size;
	bool           is64;
} bin_r_t;

typedef struct {
	size_t      end_off, props_pos, children_pos;
	uint64_t    num_props;
	const char *name;
	uint8_t     name_len;
} bin_node_t;

typedef struct {
	char        type;
	int64_t     ival;
	double      dval;
	const char *str;
	uint32_t    slen;
	fbx_arr_t   arr;
} bin_prop_t;

static inline uint32_t rd32(const uint8_t *p) {
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}
static inline uint64_t rd64(const uint8_t *p) {
	uint64_t v;
	memcpy(&v, p, 8);
	return v;
}

static bool bin_read_node(const bin_r_t *r, size_t *pos, size_t limit, bin_node_t *o) {
	size_t hdr = r->is64 ? 25 : 13;
	if (*pos + hdr > limit)
		return false;
	const uint8_t *p  = r->buf + *pos;
	uint64_t       eo = r->is64 ? rd64(p) : rd32(p), np = r->is64 ? rd64(p + 8) : rd32(p + 4), pl = r->is64 ? rd64(p + 16) : rd32(p + 8);
	uint8_t        nl = p[hdr - 1];
	if (eo == 0 && np == 0 && pl == 0 && nl == 0) {
		*pos += hdr;
		return false;
	}
	size_t pp = *pos + hdr + nl;
	if (pp > limit || eo > limit || pp + pl > eo)
		return false;
	o->end_off      = (size_t)eo;
	o->num_props    = np;
	o->props_pos    = pp;
	o->children_pos = pp + (size_t)pl;
	o->name         = (const char *)(p + hdr);
	o->name_len     = nl;
	*pos            = (size_t)eo;
	return true;
}

static bool bin_next_prop(const bin_r_t *r, size_t *pos, size_t end, bin_prop_t *o, bool decode_arr) {
	if (*pos >= end)
		return false;
	char t = (char)r->buf[(*pos)++];
	memset(o, 0, sizeof(*o));
	o->type = t;
	if (t == 'C' || t == 'Y' || t == 'I' || t == 'L' || t == 'F' || t == 'D') {
		size_t sz = (t == 'C') ? 1 : (t == 'Y') ? 2 : (t == 'I' || t == 'F') ? 4 : 8;
		if (*pos + sz > end)
			return false;
		const uint8_t *p = r->buf + *pos;
		*pos += sz;
		if (t == 'C') {
			o->ival = p[0];
			o->dval = (double)o->ival;
		}
		else if (t == 'Y') {
			int16_t v;
			memcpy(&v, p, 2);
			o->ival = v;
			o->dval = (double)v;
		}
		else if (t == 'I') {
			int32_t v;
			memcpy(&v, p, 4);
			o->ival = v;
			o->dval = (double)v;
		}
		else if (t == 'L') {
			int64_t v;
			memcpy(&v, p, 8);
			o->ival = v;
			o->dval = (double)v;
		}
		else if (t == 'F') {
			float v;
			memcpy(&v, p, 4);
			o->dval = (double)v;
			o->ival = (int64_t)v;
		}
		else {
			double v;
			memcpy(&v, p, 8);
			o->dval = v;
			o->ival = (int64_t)v;
		}
		return true;
	}
	if (t == 'S' || t == 'R') {
		if (*pos + 4 > end)
			return false;
		uint32_t len = rd32(r->buf + *pos);
		*pos += 4;
		if (*pos + len > end)
			return false;
		o->str  = (const char *)(r->buf + *pos);
		o->slen = len;
		*pos += len;
		return true;
	}
	if (t == 'f' || t == 'd' || t == 'l' || t == 'i' || t == 'b' || t == 'c') {
		if (*pos + 12 > end)
			return false;
		uint32_t cnt = rd32(r->buf + *pos), enc = rd32(r->buf + *pos + 4), cln = rd32(r->buf + *pos + 8);
		*pos += 12;
		if (*pos + cln > end)
			return false;
		size_t esz = (t == 'd' || t == 'l') ? 8 : (t == 'f' || t == 'i') ? 4 : 1;
		if (decode_arr && cnt > 0 && cnt < 200000000u) {
			size_t rb    = (size_t)cnt * esz;
			o->arr.count = (int)cnt;
			o->arr.type  = t;
			if (enc == 0 && cln >= rb)
				o->arr.offset = *pos;
			else if (enc == 1) {
				o->arr.owned = fbx_inflate(r->buf + *pos, cln, rb, r->buf + r->size);
				if (!o->arr.owned)
					o->arr.count = 0;
			}
			else
				o->arr.count = 0;
		}
		*pos += cln;
		return true;
	}
	return false;
}

static bool bin_arr(const bin_r_t *r, const bin_node_t *n, fbx_arr_t *dst) {
	size_t     p = n->props_pos;
	bin_prop_t pr;
	if (n->num_props >= 1 && bin_next_prop(r, &p, n->children_pos, &pr, true) && pr.arr.count > 0) {
		arr_free(dst);
		*dst = pr.arr;
		return true;
	}
	return false;
}

static void bin_parse_props(const bin_r_t *r, const bin_node_t *pn, fbx_node_t *n, fbx_stack_t *as, fbx_cnode_t *cn, fbx_scene_t *gs) {
	bool       is70 = pn->name_len >= 11 && pn->name[10] == '7';
	size_t     cp   = pn->children_pos;
	bin_node_t ch;
	while (bin_read_node(r, &cp, pn->end_off, &ch)) {
		if (ch.num_props < (is70 ? 5u : 4u))
			continue;
		size_t     pp = ch.props_pos;
		bin_prop_t p0, sk, pv[3];
		if (!bin_next_prop(r, &pp, ch.children_pos, &p0, false) || p0.type != 'S')
			continue;
		for (int k = 0; k < (is70 ? 3 : 2); ++k)
			bin_next_prop(r, &pp, ch.children_pos, &sk, false);
		memset(pv, 0, sizeof(pv));
		int nv = 0;
		while (nv < 3 && pp < ch.children_pos && bin_next_prop(r, &pp, ch.children_pos, &pv[nv], false))
			nv++;
		if (nv >= 1)
			apply_prop(n, as, cn, gs, p0.str, p0.slen, pv[0].dval, pv[1].dval, pv[2].dval, pv[0].ival);
	}
}

static void bin_parse_layer(const bin_r_t *r, const bin_node_t *ln, fbx_layer_t *lay, const char *dn, const char *in) {
	size_t     pp = ln->props_pos;
	bin_prop_t pr;
	if (ln->num_props >= 1 && bin_next_prop(r, &pp, ln->children_pos, &pr, false))
		lay->layer_id = (int)pr.ival;
	size_t     cp = ln->children_pos;
	bin_node_t ch;
	while (bin_read_node(r, &cp, ln->end_off, &ch)) {
		size_t p2 = ch.props_pos;
		if (s_eq(ch.name, ch.name_len, "MappingInformationType") && bin_next_prop(r, &p2, ch.children_pos, &pr, false) && pr.type == 'S')
			lay->map = parse_map_type(pr.str, pr.slen);
		else if (s_eq(ch.name, ch.name_len, "ReferenceInformationType") && bin_next_prop(r, &p2, ch.children_pos, &pr, false) && pr.type == 'S')
			lay->indexed = (pr.slen >= 5 && memcmp(pr.str, "Index", 5) == 0);
		else if (s_eq(ch.name, ch.name_len, dn))
			bin_arr(r, &ch, &lay->data);
		else if (in && s_eq(ch.name, ch.name_len, in))
			bin_arr(r, &ch, &lay->idx);
	}
}

static bool parse_binary_fbx(fbx_scene_t *sc, const uint8_t *buf, size_t size, bool need_skin) {
	if (size < 27)
		return false;
	bin_r_t    r   = {buf, size, rd32(buf + 23) >= 7500};
	size_t     pos = 27;
	bin_node_t top, on, ch;
	while (bin_read_node(&r, &pos, size, &top)) {
		if (s_eq(top.name, top.name_len, "GlobalSettings")) {
			size_t cp = top.children_pos;
			while (bin_read_node(&r, &cp, top.end_off, &ch))
				if (s_eq(ch.name, ch.name_len, "Properties70"))
					bin_parse_props(&r, &ch, NULL, NULL, NULL, sc);
		}
		else if (s_eq(top.name, top.name_len, "Objects")) {
			size_t cp = top.children_pos;
			while (bin_read_node(&r, &cp, top.end_off, &on)) {
				if (on.num_props < 2)
					continue;
				size_t     pp = on.props_pos;
				bin_prop_t p0, p1, p2;
				memset(&p2, 0, sizeof(p2));
				if (!bin_next_prop(&r, &pp, on.children_pos, &p0, false) || !bin_next_prop(&r, &pp, on.children_pos, &p1, false))
					continue;
				if (on.num_props >= 3)
					bin_next_prop(&r, &pp, on.children_pos, &p2, false);
				int64_t     id = (p0.type == 'L' || p0.type == 'I') ? p0.ival : fnv1a_str(p0.str, p0.slen);
				const char *nm = (p0.type == 'S') ? p0.str : p1.str, *st = (p0.type == 'S') ? p1.str : p2.str;
				uint32_t    nl = (p0.type == 'S') ? p0.slen : p1.slen, sl = (p0.type == 'S') ? p1.slen : p2.slen;
				size_t      c2 = on.children_pos;
				if (s_eq(on.name, on.name_len, "Geometry") && s_eq(st, sl, "Mesh")) {
					fbx_geom_t *g = scene_add_geom(sc, id);
					while (bin_read_node(&r, &c2, on.end_off, &ch)) {
						if (s_eq(ch.name, ch.name_len, "Vertices"))
							bin_arr(&r, &ch, &g->verts);
						else if (s_eq(ch.name, ch.name_len, "PolygonVertexIndex"))
							bin_arr(&r, &ch, &g->pvi);
						else if (s_eq(ch.name, ch.name_len, "LayerElementNormal") && g->normal.map == MAP_NONE)
							bin_parse_layer(&r, &ch, &g->normal, "Normals", "NormalsIndex");
						else if (s_eq(ch.name, ch.name_len, "LayerElementUV") && g->uv_count < MAX_UV_SETS) {
							fbx_layer_t *u = &g->uvs[g->uv_count];
							memset(u, 0, sizeof(*u));
							bin_parse_layer(&r, &ch, u, "UV", "UVIndex");
							if (u->map != MAP_NONE && u->data.count > 0)
								g->uv_count++;
							else {
								arr_free(&u->data);
								arr_free(&u->idx);
							}
						}
						else if (s_eq(ch.name, ch.name_len, "LayerElementColor") && g->color.map == MAP_NONE)
							bin_parse_layer(&r, &ch, &g->color, "Colors", "ColorIndex");
						else if (s_eq(ch.name, ch.name_len, "LayerElementMaterial") && g->mat.map == MAP_NONE)
							bin_parse_layer(&r, &ch, &g->mat, "Materials", NULL);
					}
				}
				else if (s_eq(on.name, on.name_len, "Model")) {
					fbx_node_t *n = scene_add_node(sc, id, clean_fbx_name(nm, nl));
					while (bin_read_node(&r, &c2, on.end_off, &ch))
						if (s_eq(ch.name, ch.name_len, "Properties70") || s_eq(ch.name, ch.name_len, "Properties60"))
							bin_parse_props(&r, &ch, n, NULL, NULL, NULL);
				}
				else if (s_eq(on.name, on.name_len, "Material")) {
					DYN_GROW(sc->mats, sc->mat_count, sc->mat_cap, fbx_mat_t);
					sc->mats[sc->mat_count].id     = id;
					sc->mats[sc->mat_count++].name = clean_fbx_name(nm, nl);
				}
				else if (need_skin && s_eq(on.name, on.name_len, "Deformer")) {
					if (s_eq(st, sl, "Skin")) {
						DYN_GROW(sc->skins, sc->skin_count, sc->skin_cap, fbx_skin_t);
						memset(&sc->skins[sc->skin_count], 0, sizeof(fbx_skin_t));
						sc->skins[sc->skin_count++].id = id;
					}
					else if (s_eq(st, sl, "Cluster")) {
						fbx_cluster_t *cl = scene_add_cluster(sc, id);
						while (bin_read_node(&r, &c2, on.end_off, &ch)) {
							fbx_arr_t ta = {0};
							if (s_eq(ch.name, ch.name_len, "Indexes"))
								bin_arr(&r, &ch, &cl->indices);
							else if (s_eq(ch.name, ch.name_len, "Weights"))
								bin_arr(&r, &ch, &cl->weights);
							else if (s_eq(ch.name, ch.name_len, "Transform") && bin_arr(&r, &ch, &ta)) {
								read_mat16(sc, &ta, cl->transform, &cl->has_transform);
								arr_free(&ta);
							}
							else if (s_eq(ch.name, ch.name_len, "TransformLink") && bin_arr(&r, &ch, &ta)) {
								read_mat16(sc, &ta, cl->transform_link, &cl->has_link);
								arr_free(&ta);
							}
						}
					}
				}
				else if (need_skin && s_eq(on.name, on.name_len, "AnimationStack")) {
					DYN_GROW(sc->stacks, sc->stack_count, sc->stack_cap, fbx_stack_t);
					fbx_stack_t *as = &sc->stacks[sc->stack_count++];
					memset(as, 0, sizeof(*as));
					as->id = id;
					while (bin_read_node(&r, &c2, on.end_off, &ch))
						if (s_eq(ch.name, ch.name_len, "Properties70"))
							bin_parse_props(&r, &ch, NULL, as, NULL, NULL);
				}
				else if (need_skin && s_eq(on.name, on.name_len, "AnimationLayer")) {
					DYN_GROW(sc->alayers, sc->alayer_count, sc->alayer_cap, fbx_alayer_t);
					memset(&sc->alayers[sc->alayer_count], 0, sizeof(fbx_alayer_t));
					sc->alayers[sc->alayer_count++].id = id;
				}
				else if (need_skin && s_eq(on.name, on.name_len, "AnimationCurveNode")) {
					DYN_GROW(sc->cnodes, sc->cnode_count, sc->cnode_cap, fbx_cnode_t);
					fbx_cnode_t *cn = &sc->cnodes[sc->cnode_count++];
					memset(cn, 0, sizeof(*cn));
					cn->id        = id;
					cn->curves[0] = cn->curves[1] = cn->curves[2] = -1;
					while (bin_read_node(&r, &c2, on.end_off, &ch))
						if (s_eq(ch.name, ch.name_len, "Properties70"))
							bin_parse_props(&r, &ch, NULL, NULL, cn, NULL);
				}
				else if (need_skin && s_eq(on.name, on.name_len, "AnimationCurve")) {
					DYN_GROW(sc->curves, sc->curve_count, sc->curve_cap, fbx_curve_t);
					fbx_curve_t *cv = &sc->curves[sc->curve_count++];
					memset(cv, 0, sizeof(*cv));
					cv->id = id;
					while (bin_read_node(&r, &c2, on.end_off, &ch)) {
						if (s_eq(ch.name, ch.name_len, "KeyTime"))
							bin_arr(&r, &ch, &cv->times);
						else if (s_eq(ch.name, ch.name_len, "KeyValueFloat"))
							bin_arr(&r, &ch, &cv->values);
						else if (s_eq(ch.name, ch.name_len, "KeyAttrFlags"))
							bin_arr(&r, &ch, &cv->flags);
						else if (s_eq(ch.name, ch.name_len, "KeyAttrDataFloat"))
							bin_arr(&r, &ch, &cv->attrs);
						else if (s_eq(ch.name, ch.name_len, "KeyAttrRefCount"))
							bin_arr(&r, &ch, &cv->refs);
					}
				}
			}
		}
		else if (s_eq(top.name, top.name_len, "Connections")) {
			size_t cp = top.children_pos;
			while (bin_read_node(&r, &cp, top.end_off, &ch)) {
				if (ch.num_props < 3)
					continue;
				size_t     pp = ch.props_pos;
				bin_prop_t p0, p1, p2, p3;
				memset(&p3, 0, sizeof(p3));
				if (!bin_next_prop(&r, &pp, ch.children_pos, &p0, false) || !bin_next_prop(&r, &pp, ch.children_pos, &p1, false) ||
				    !bin_next_prop(&r, &pp, ch.children_pos, &p2, false))
					continue;
				if (ch.num_props >= 4)
					bin_next_prop(&r, &pp, ch.children_pos, &p3, false);
				DYN_GROW(sc->conns, sc->conn_count, sc->conn_cap, fbx_conn_t);
				fbx_conn_t *c = &sc->conns[sc->conn_count++];
				c->child      = (p1.type == 'S') ? fnv1a_str(p1.str, p1.slen) : p1.ival;
				c->parent     = (p2.type == 'S') ? fnv1a_str(p2.str, p2.slen) : p2.ival;
				c->prop[0]    = '\0';
				if (p3.type == 'S' && p3.slen > 0) {
					size_t l = p3.slen < 31 ? p3.slen : 31;
					memcpy(c->prop, p3.str, l);
					c->prop[l] = '\0';
				}
			}
		}
	}
	return sc->node_count > 0 || sc->geom_count > 0;
}

// ---- ASCII FBX Reader (v6.x & v7.x) ----

typedef struct {
	const char *p, *end;
} asc_r_t;

static void asc_ws(asc_r_t *r, bool skip_comma) {
	for (;;) {
		while (r->p < r->end && (*r->p == ' ' || *r->p == '\t' || *r->p == '\r' || *r->p == '\n' || (skip_comma && *r->p == ',')))
			r->p++;
		if (r->p < r->end && *r->p == ';') {
			while (r->p < r->end && *r->p != '\n')
				r->p++;
		}
		else
			break;
	}
}

static bool asc_ident(asc_r_t *r, const char **s, size_t *n) {
	asc_ws(r, false);
	const char *st = r->p;
	while (r->p < r->end && ((*r->p >= 'A' && *r->p <= 'Z') || (*r->p >= 'a' && *r->p <= 'z') || (*r->p >= '0' && *r->p <= '9') || *r->p == '_'))
		r->p++;
	*s = st;
	*n = (size_t)(r->p - st);
	return *n > 0;
}

static bool asc_str(asc_r_t *r, const char **s, size_t *n) {
	asc_ws(r, true);
	if (r->p >= r->end || *r->p != '"')
		return false;
	const char *st = ++r->p;
	while (r->p < r->end && *r->p != '"')
		r->p++;
	*s = st;
	*n = (size_t)(r->p - st);
	if (r->p < r->end)
		r->p++;
	return true;
}

static bool asc_num(asc_r_t *r, double *dv, int64_t *iv) {
	asc_ws(r, true);
	if (r->p >= r->end)
		return false;
	char c = *r->p;
	if (!((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.'))
		return false;
	const char *st = r->p, *q = st + (c == '-' || c == '+' ? 1 : 0);
	char       *ep = NULL;
	while (q < r->end && *q >= '0' && *q <= '9')
		q++;
	if (q < r->end && (*q == '.' || *q == 'e' || *q == 'E')) {
		double v = strtod(st, &ep);
		if (ep == st)
			return false;
		r->p = ep;
		if (dv)
			*dv = v;
		if (iv)
			*iv = (int64_t)v;
		return true;
	}
	long long v = strtoll(st, &ep, 10);
	if (ep == st)
		return false;
	r->p = ep;
	if (iv)
		*iv = (int64_t)v;
	if (dv)
		*dv = (double)v;
	return true;
}

static void asc_skip_block(asc_r_t *r) {
	for (int d = 1; r->p < r->end && d > 0;) {
		char c = *r->p++;
		if (c == '"') {
			while (r->p < r->end && *r->p++ != '"') {
			}
		}
		else if (c == ';') {
			while (r->p < r->end && *r->p++ != '\n') {
			}
		}
		else if (c == '{')
			d++;
		else if (c == '}')
			d--;
	}
}

static void asc_skip_node(asc_r_t *r) {
	for (;;) {
		asc_ws(r, false);
		if (r->p >= r->end || *r->p == '}')
			return;
		if (*r->p == '{') {
			r->p++;
			asc_skip_block(r);
			return;
		}
		if (*r->p == ',' || *r->p == '*') {
			r->p++;
			continue;
		}
		const char *s, *save = r->p;
		size_t      n;
		double      d;
		if (*r->p == '"' && asc_str(r, &s, &n))
			continue;
		if (asc_num(r, &d, NULL))
			continue;
		if (asc_ident(r, &s, &n)) {
			asc_ws(r, false);
			if (r->p < r->end && *r->p == ':') {
				r->p = save;
				return;
			}
			continue;
		}
		r->p++;
	}
}

static bool asc_enter(asc_r_t *r) {
	asc_ws(r, false);
	if (r->p < r->end && *r->p == '{') {
		r->p++;
		return true;
	}
	return false;
}

static bool asc_key(asc_r_t *r, const char **k, size_t *kl) {
	asc_ws(r, false);
	if (r->p >= r->end || *r->p == '}') {
		if (r->p < r->end)
			r->p++;
		return false;
	}
	if (!asc_ident(r, k, kl))
		return false;
	asc_ws(r, false);
	if (r->p < r->end && *r->p == ':')
		r->p++;
	return true;
}

static bool asc_read_arr(asc_r_t *r, fbx_arr_t *dst, char type) {
	asc_ws(r, false);
	int  hint   = 0;
	bool braced = false;
	if (r->p < r->end && *r->p == '*') {
		r->p++;
		int64_t h = 0;
		asc_num(r, NULL, &h);
		hint = (int)h;
	}
	if (asc_enter(r)) {
		braced = true;
		const char *k;
		size_t      kl;
		if (asc_ident(r, &k, &kl)) {
			asc_ws(r, false);
			if (r->p < r->end && *r->p == ':')
				r->p++;
		}
	}
	size_t   esz = (type == 'd' || type == 'l') ? 8 : 4;
	int      cap = hint > 0 ? hint : 16, cnt = 0;
	uint8_t *buf = (uint8_t *)malloc(esz * (size_t)cap);
	for (;;) {
		asc_ws(r, false);
		if (r->p >= r->end || *r->p == '}')
			break;
		if (*r->p == ',') {
			r->p++;
			continue;
		}
		double  dv = 0;
		int64_t iv = 0;
		if (!asc_num(r, &dv, &iv))
			break;
		if (cnt >= cap) {
			cap *= 2;
			buf = (uint8_t *)realloc(buf, esz * (size_t)cap);
		}
		if (type == 'd')
			memcpy(buf + (size_t)cnt * 8, &dv, 8);
		else if (type == 'f') {
			float fv = (float)dv;
			memcpy(buf + (size_t)cnt * 4, &fv, 4);
		}
		else if (type == 'i') {
			int32_t i32 = (int32_t)iv;
			memcpy(buf + (size_t)cnt * 4, &i32, 4);
		}
		else
			memcpy(buf + (size_t)cnt * 8, &iv, 8);
		cnt++;
	}
	if (braced) {
		asc_ws(r, false);
		if (r->p < r->end && *r->p == '}')
			r->p++;
	}
	arr_free(dst);
	if (cnt > 0) {
		dst->owned = buf;
		dst->count = cnt;
		dst->type  = type;
		return true;
	}
	free(buf);
	return false;
}

static void asc_parse_layer(asc_r_t *r, fbx_layer_t *lay, const char *dn, const char *in, char dt) {
	int64_t lid = 0;
	asc_num(r, NULL, &lid);
	lay->layer_id = (int)lid;
	if (!asc_enter(r))
		return;
	const char *k, *s;
	size_t      kl, sl;
	while (asc_key(r, &k, &kl)) {
		if (s_eq(k, kl, "MappingInformationType") && asc_str(r, &s, &sl))
			lay->map = parse_map_type(s, sl);
		else if (s_eq(k, kl, "ReferenceInformationType") && asc_str(r, &s, &sl))
			lay->indexed = (sl >= 5 && memcmp(s, "Index", 5) == 0);
		else if (s_eq(k, kl, dn))
			asc_read_arr(r, &lay->data, dt);
		else if (in && s_eq(k, kl, in))
			asc_read_arr(r, &lay->idx, 'i');
		else
			asc_skip_node(r);
	}
}

static bool asc_parse_geom_field(asc_r_t *r, fbx_geom_t *g, const char *k, size_t kl) {
	if (s_eq(k, kl, "Vertices")) {
		asc_read_arr(r, &g->verts, 'd');
		return true;
	}
	if (s_eq(k, kl, "PolygonVertexIndex")) {
		asc_read_arr(r, &g->pvi, 'i');
		return true;
	}
	if (s_eq(k, kl, "LayerElementNormal") && g->normal.map == MAP_NONE) {
		asc_parse_layer(r, &g->normal, "Normals", "NormalsIndex", 'd');
		return true;
	}
	if (s_eq(k, kl, "LayerElementUV") && g->uv_count < MAX_UV_SETS) {
		fbx_layer_t *u = &g->uvs[g->uv_count];
		memset(u, 0, sizeof(*u));
		asc_parse_layer(r, u, "UV", "UVIndex", 'd');
		if (u->map != MAP_NONE && u->data.count > 0)
			g->uv_count++;
		else {
			arr_free(&u->data);
			arr_free(&u->idx);
		}
		return true;
	}
	if (s_eq(k, kl, "LayerElementColor") && g->color.map == MAP_NONE) {
		asc_parse_layer(r, &g->color, "Colors", "ColorIndex", 'd');
		return true;
	}
	if (s_eq(k, kl, "LayerElementMaterial") && g->mat.map == MAP_NONE) {
		asc_parse_layer(r, &g->mat, "Materials", NULL, 'i');
		return true;
	}
	return false;
}

static void asc_parse_props(asc_r_t *r, fbx_node_t *n, fbx_stack_t *as, fbx_cnode_t *cn, fbx_scene_t *gs, bool is70) {
	if (!asc_enter(r))
		return;
	const char *k, *pn, *s;
	size_t      kl, pl, sl;
	while (asc_key(r, &k, &kl)) {
		if (!asc_str(r, &pn, &pl)) {
			asc_skip_node(r);
			continue;
		}
		for (int i = 0; i < (is70 ? 3 : 2); ++i)
			asc_str(r, &s, &sl);
		double  dv[3] = {0, 0, 0};
		int64_t iv    = 0;
		int     nv    = 0;
		while (nv < 3 && asc_num(r, &dv[nv], nv == 0 ? &iv : NULL))
			nv++;
		asc_skip_node(r);
		if (nv >= 1)
			apply_prop(n, as, cn, gs, pn, pl, dv[0], dv[1], dv[2], iv);
	}
}

static bool parse_ascii_fbx(fbx_scene_t *sc, const uint8_t *buf, size_t size, bool need_skin) {
	asc_r_t     r = {(const char *)buf, (const char *)buf + size};
	const char *k, *ok, *ck;
	size_t      kl, ol, cl;
	while (asc_key(&r, &k, &kl)) {
		if (s_eq(k, kl, "GlobalSettings") && asc_enter(&r)) {
			while (asc_key(&r, &ck, &cl))
				if (s_eq(ck, cl, "Properties70"))
					asc_parse_props(&r, NULL, NULL, NULL, sc, true);
				else
					asc_skip_node(&r);
		}
		else if (s_eq(k, kl, "Objects") && asc_enter(&r)) {
			while (asc_key(&r, &ok, &ol)) {
				int64_t     id = 0;
				const char *nm = "", *st = "";
				size_t      nl = 0, sl = 0;
				bool        has_id = asc_num(&r, NULL, &id);
				asc_str(&r, &nm, &nl);
				asc_str(&r, &st, &sl);
				if (!has_id)
					id = fnv1a_str(nm, nl);
				if (!asc_enter(&r)) {
					asc_skip_node(&r);
					continue;
				}
				if (s_eq(ok, ol, "Geometry") && s_eq(st, sl, "Mesh")) {
					fbx_geom_t *g = scene_add_geom(sc, id);
					while (asc_key(&r, &ck, &cl))
						if (!asc_parse_geom_field(&r, g, ck, cl))
							asc_skip_node(&r);
				}
				else if (s_eq(ok, ol, "Model")) {
					fbx_node_t *n   = scene_add_node(sc, id, clean_fbx_name(nm, nl));
					fbx_geom_t *v6g = NULL;
					while (asc_key(&r, &ck, &cl)) {
						if (s_eq(ck, cl, "Properties70") || s_eq(ck, cl, "Properties60"))
							asc_parse_props(&r, n, NULL, NULL, NULL, ck[10] == '7');
						else if (s_eq(ck, cl, "Vertices") || s_eq(ck, cl, "PolygonVertexIndex") || (cl > 12 && memcmp(ck, "LayerElement", 12) == 0)) {
							if (!v6g) {
								int gi  = sc->geom_count;
								v6g     = scene_add_geom(sc, id ^ 0x563647454f4dLL);
								n->geom = gi;
							}
							if (!asc_parse_geom_field(&r, v6g, ck, cl))
								asc_skip_node(&r);
						}
						else
							asc_skip_node(&r);
					}
				}
				else if (s_eq(ok, ol, "Material")) {
					DYN_GROW(sc->mats, sc->mat_count, sc->mat_cap, fbx_mat_t);
					sc->mats[sc->mat_count].id     = id;
					sc->mats[sc->mat_count++].name = clean_fbx_name(nm, nl);
					asc_skip_block(&r);
				}
				else if (need_skin && s_eq(ok, ol, "Deformer") && s_eq(st, sl, "Skin")) {
					DYN_GROW(sc->skins, sc->skin_count, sc->skin_cap, fbx_skin_t);
					memset(&sc->skins[sc->skin_count], 0, sizeof(fbx_skin_t));
					sc->skins[sc->skin_count++].id = id;
					asc_skip_block(&r);
				}
				else if (need_skin && s_eq(ok, ol, "Deformer") && s_eq(st, sl, "Cluster")) {
					fbx_cluster_t *cl_o = scene_add_cluster(sc, id);
					while (asc_key(&r, &ck, &cl)) {
						fbx_arr_t ta = {0};
						if (s_eq(ck, cl, "Indexes"))
							asc_read_arr(&r, &cl_o->indices, 'i');
						else if (s_eq(ck, cl, "Weights"))
							asc_read_arr(&r, &cl_o->weights, 'd');
						else if (s_eq(ck, cl, "Transform") && asc_read_arr(&r, &ta, 'd')) {
							read_mat16(sc, &ta, cl_o->transform, &cl_o->has_transform);
							arr_free(&ta);
						}
						else if (s_eq(ck, cl, "TransformLink") && asc_read_arr(&r, &ta, 'd')) {
							read_mat16(sc, &ta, cl_o->transform_link, &cl_o->has_link);
							arr_free(&ta);
						}
						else
							asc_skip_node(&r);
					}
				}
				else if (need_skin && s_eq(ok, ol, "AnimationStack")) {
					DYN_GROW(sc->stacks, sc->stack_count, sc->stack_cap, fbx_stack_t);
					fbx_stack_t *as = &sc->stacks[sc->stack_count++];
					memset(as, 0, sizeof(*as));
					as->id = id;
					while (asc_key(&r, &ck, &cl))
						if (s_eq(ck, cl, "Properties70"))
							asc_parse_props(&r, NULL, as, NULL, NULL, true);
						else
							asc_skip_node(&r);
				}
				else if (need_skin && s_eq(ok, ol, "AnimationLayer")) {
					DYN_GROW(sc->alayers, sc->alayer_count, sc->alayer_cap, fbx_alayer_t);
					memset(&sc->alayers[sc->alayer_count], 0, sizeof(fbx_alayer_t));
					sc->alayers[sc->alayer_count++].id = id;
					asc_skip_block(&r);
				}
				else if (need_skin && s_eq(ok, ol, "AnimationCurveNode")) {
					DYN_GROW(sc->cnodes, sc->cnode_count, sc->cnode_cap, fbx_cnode_t);
					fbx_cnode_t *cn = &sc->cnodes[sc->cnode_count++];
					memset(cn, 0, sizeof(*cn));
					cn->id        = id;
					cn->curves[0] = cn->curves[1] = cn->curves[2] = -1;
					while (asc_key(&r, &ck, &cl))
						if (s_eq(ck, cl, "Properties70"))
							asc_parse_props(&r, NULL, NULL, cn, NULL, true);
						else
							asc_skip_node(&r);
				}
				else if (need_skin && s_eq(ok, ol, "AnimationCurve")) {
					DYN_GROW(sc->curves, sc->curve_count, sc->curve_cap, fbx_curve_t);
					fbx_curve_t *cv = &sc->curves[sc->curve_count++];
					memset(cv, 0, sizeof(*cv));
					cv->id = id;
					while (asc_key(&r, &ck, &cl)) {
						if (s_eq(ck, cl, "KeyTime"))
							asc_read_arr(&r, &cv->times, 'l');
						else if (s_eq(ck, cl, "KeyValueFloat"))
							asc_read_arr(&r, &cv->values, 'f');
						else if (s_eq(ck, cl, "KeyAttrFlags"))
							asc_read_arr(&r, &cv->flags, 'i');
						else if (s_eq(ck, cl, "KeyAttrDataFloat"))
							asc_read_arr(&r, &cv->attrs, 'f');
						else if (s_eq(ck, cl, "KeyAttrRefCount"))
							asc_read_arr(&r, &cv->refs, 'i');
						else
							asc_skip_node(&r);
					}
				}
				else
					asc_skip_block(&r);
			}
		}
		else if (s_eq(k, kl, "Connections") && asc_enter(&r)) {
			while (asc_key(&r, &ck, &cl)) {
				const char *ct, *s1, *s2, *sp = NULL;
				size_t      ctl, l1, l2, spl  = 0;
				if (!asc_str(&r, &ct, &ctl)) {
					asc_skip_node(&r);
					continue;
				}
				int64_t id1 = 0, id2 = 0;
				if (!asc_num(&r, NULL, &id1) && asc_str(&r, &s1, &l1))
					id1 = fnv1a_str(s1, l1);
				if (!asc_num(&r, NULL, &id2) && asc_str(&r, &s2, &l2))
					id2 = fnv1a_str(s2, l2);
				asc_str(&r, &sp, &spl);
				asc_skip_node(&r);
				DYN_GROW(sc->conns, sc->conn_count, sc->conn_cap, fbx_conn_t);
				fbx_conn_t *c = &sc->conns[sc->conn_count++];
				c->child      = id1;
				c->parent     = id2;
				c->prop[0]    = '\0';
				if (sp && spl > 0) {
					size_t l = spl < 31 ? spl : 31;
					memcpy(c->prop, sp, l);
					c->prop[l] = '\0';
				}
			}
		}
		else
			asc_skip_node(&r);
	}
	return sc->node_count > 0 || sc->geom_count > 0;
}

// ---- Transforms, Scene Resolution & Animation Curves ----

static void eval_node_world(fbx_scene_t *sc, int ni, const double *t_ov, const double *r_ov, const double *s_ov, const double *pre_ov, const double *post_ov) {
	fbx_node_t   *n  = &sc->nodes[ni];
	const double *ti = t_ov ? t_ov : n->lcl_t, *ri = r_ov ? r_ov : n->lcl_r, *si = s_ov ? s_ov : n->lcl_s;
	const double *pr = pre_ov ? pre_ov : n->pre_r, *po = post_ov ? post_ov : n->post_r;
	double        lt[3] = {(-n->scl_p[0]) * si[0] + n->scl_p[0] + n->scl_o[0] - n->rot_p[0], (-n->scl_p[1]) * si[1] + n->scl_p[1] + n->scl_o[1] - n->rot_p[1],
	                       (-n->scl_p[2]) * si[2] + n->scl_p[2] + n->scl_o[2] - n->rot_p[2]};
	double        lq[4] = {0, 0, 0, 1}, ls[3] = {si[0], si[1], si[2]}, l2p[12], ul2p[12];
	if (po[0] != 0 || po[1] != 0 || po[2] != 0) {
		double q[4];
		euler_to_quat(q, po, 0);
		q[0] = -q[0];
		q[1] = -q[1];
		q[2] = -q[2];
		quat_mul(lq, q, lq);
		quat_rot(lt, q);
	}
	if (ri[0] != 0 || ri[1] != 0 || ri[2] != 0) {
		double q[4];
		euler_to_quat(q, ri, n->rot_order);
		quat_mul(lq, q, lq);
		quat_rot(lt, q);
	}
	if (pr[0] != 0 || pr[1] != 0 || pr[2] != 0) {
		double q[4];
		euler_to_quat(q, pr, 0);
		quat_mul(lq, q, lq);
		quat_rot(lt, q);
	}
	for (int k = 0; k < 3; ++k) {
		lt[k] += n->rot_p[k] + n->rot_o[k] + ti[k];
		n->inherit_scale[k] = ls[k];
	}
	if (n->parent >= 0) {
		fbx_node_t *p = &sc->nodes[n->parent];
		if (n->inherit_type == 1) {
			trs_to_mat(l2p, lt, lq, ls);
			trs_to_mat(ul2p, lt, lq, NULL);
			mat_mul(n->node_to_world, p->node_to_world, l2p);
			mat_mul(n->unscaled_to_world, p->node_to_world, ul2p);
		}
		else {
			double ts[3] = {ls[0], ls[1], ls[2]}, tt[3] = {lt[0] * p->inherit_scale[0], lt[1] * p->inherit_scale[1], lt[2] * p->inherit_scale[2]};
			if (n->inherit_type == 0)
				for (int k = 0; k < 3; ++k)
					ts[k] *= p->inherit_scale[k];
			memcpy(n->inherit_scale, ts, sizeof(ts));
			trs_to_mat(l2p, tt, lq, ts);
			trs_to_mat(ul2p, tt, lq, NULL);
			mat_mul(n->node_to_world, p->unscaled_to_world, l2p);
			mat_mul(n->unscaled_to_world, p->unscaled_to_world, ul2p);
		}
	}
	else {
		trs_to_mat(n->node_to_world, lt, lq, ls);
		trs_to_mat(n->unscaled_to_world, lt, lq, NULL);
	}
	if (n->has_geo_xform)
		mat_mul(n->geo_to_world, n->node_to_world, n->geo_to_node);
	else
		memcpy(n->geo_to_world, n->node_to_world, sizeof(n->geo_to_world));
}

static void node_normal_mat(const fbx_node_t *n, double out[12]) {
	if (n->has_geo_xform) {
		double gr[4], grm[12], comb[12], z[3] = {0, 0, 0};
		euler_to_quat(gr, n->geo_r, 0);
		trs_to_mat(grm, z, gr, NULL);
		mat_mul(comb, n->node_to_world, grm);
		mat_inv_core(out, comb, true);
	}
	else
		mat_inv_core(out, n->node_to_world, true);
}

static void topo_dfs(fbx_scene_t *sc, int ni, uint8_t *vis, int *cnt) {
	if (vis[ni])
		return;
	vis[ni] = 1;
	if (sc->nodes[ni].parent >= 0)
		topo_dfs(sc, sc->nodes[ni].parent, vis, cnt);
	sc->topo_order[(*cnt)++] = ni;
}

static void resolve_scene(fbx_scene_t *sc, bool need_skin) {
	static const double fps_tbl[18] = {30, 120, 100, 60, 50, 48, 30, 30, 29.97, 29.97, 25, 24, 1000, 23.976, 24, 96, 72, 59.94};
	sc->fps = (sc->time_mode == 14 && sc->custom_fps > 0) ? sc->custom_fps : (sc->time_mode >= 0 && sc->time_mode < 18) ? fps_tbl[sc->time_mode] : 30.0;

	id_map_build(sc);
	for (int i = 0; i < sc->conn_count; ++i) {
		const fbx_conn_t     *c  = &sc->conns[i];
		const fbx_id_entry_t *ch = id_map_find(sc, c->child), *pa = id_map_find(sc, c->parent);
		if (!ch || !pa)
			continue;
		if (ch->tag == OBJ_NODE && pa->tag == OBJ_NODE)
			sc->nodes[ch->idx].parent = pa->idx;
		else if (ch->tag == OBJ_GEOM && pa->tag == OBJ_NODE)
			sc->nodes[pa->idx].geom = ch->idx;
		else if (ch->tag == OBJ_MAT && pa->tag == OBJ_NODE) {
			fbx_node_t *n = &sc->nodes[pa->idx];
			DYN_GROW(n->mats, n->mat_count, n->mat_cap, int);
			n->mats[n->mat_count++] = ch->idx;
		}
		else if (need_skin) {
			if (ch->tag == OBJ_SKIN && pa->tag == OBJ_GEOM)
				sc->geoms[pa->idx].skin_idx = ch->idx;
			else if (ch->tag == OBJ_SKIN && pa->tag == OBJ_NODE && sc->nodes[pa->idx].geom >= 0)
				sc->geoms[sc->nodes[pa->idx].geom].skin_idx = ch->idx;
			else if (ch->tag == OBJ_CLUSTER && pa->tag == OBJ_SKIN) {
				fbx_skin_t *sk = &sc->skins[pa->idx];
				DYN_GROW(sk->clusters, sk->cluster_count, sk->cluster_cap, int);
				sk->clusters[sk->cluster_count++] = ch->idx;
			}
			else if (ch->tag == OBJ_NODE && pa->tag == OBJ_CLUSTER)
				sc->clusters[pa->idx].bone_node = ch->idx;
			else if (ch->tag == OBJ_LAYER && pa->tag == OBJ_STACK) {
				fbx_stack_t *as = &sc->stacks[pa->idx];
				DYN_GROW(as->layers, as->layer_count, as->layer_cap, int);
				as->layers[as->layer_count++] = ch->idx;
			}
			else if (ch->tag == OBJ_CNODE && pa->tag == OBJ_LAYER) {
				fbx_alayer_t *al = &sc->alayers[pa->idx];
				DYN_GROW(al->cnodes, al->cnode_count, al->cnode_cap, int);
				al->cnodes[al->cnode_count++] = ch->idx;
			}
			else if (ch->tag == OBJ_CNODE && pa->tag == OBJ_NODE) {
				static const char *ap[5] = {"Lcl Translation", "Lcl Rotation", "Lcl Scaling", "PreRotation", "PostRotation"};
				for (int k = 0; k < 5; ++k)
					if (strcmp(c->prop, ap[k]) == 0)
						sc->nodes[pa->idx].anim_cn[k] = ch->idx;
			}
			else if (ch->tag == OBJ_CURVE && pa->tag == OBJ_CNODE && c->prop[0] == 'd' && c->prop[1] == '|') {
				int ax = c->prop[2] == 'X' ? 0 : c->prop[2] == 'Y' ? 1 : c->prop[2] == 'Z' ? 2 : -1;
				if (ax >= 0)
					sc->cnodes[pa->idx].curves[ax] = ch->idx;
			}
		}
	}

	for (int i = 0; i < sc->node_count; ++i) {
		fbx_node_t *n = &sc->nodes[i];
		if (n->has_geo_xform) {
			double gq[4];
			euler_to_quat(gq, n->geo_r, 0);
			trs_to_mat(n->geo_to_node, n->geo_t, gq, n->geo_s);
		}
		else
			mat_id(n->geo_to_node);
	}
	sc->topo_order = (int *)malloc(sizeof(int) * (size_t)(sc->node_count > 0 ? sc->node_count : 1));
	uint8_t *vis   = (uint8_t *)calloc((size_t)(sc->node_count > 0 ? sc->node_count : 1), 1);
	int      tcnt  = 0;
	for (int i = 0; i < sc->node_count; ++i)
		topo_dfs(sc, i, vis, &tcnt);
	free(vis);
	for (int i = 0; i < sc->node_count; ++i)
		eval_node_world(sc, sc->topo_order[i], NULL, NULL, NULL, NULL, NULL);

	for (int gi = 0; gi < sc->geom_count; ++gi) {
		fbx_geom_t *g = &sc->geoms[gi];
		for (int a = 0; a < g->uv_count; ++a)
			for (int b = a + 1; b < g->uv_count; ++b)
				if (g->uvs[b].layer_id < g->uvs[a].layer_id) {
					fbx_layer_t t = g->uvs[a];
					g->uvs[a]     = g->uvs[b];
					g->uvs[b]     = t;
				}
		if (g->verts.count < 3 || g->pvi.count < 3)
			continue;
		const void *pvi = arr_ptr(sc, &g->pvi);
		for (int k = 0, fv = 0; k < g->pvi.count; ++k) {
			fv++;
			if (rd_i32_u(pvi, k) < 0) {
				if (fv >= 3) {
					g->num_tris += fv - 2;
					if (fv > g->max_face_verts)
						g->max_face_verts = fv;
				}
				g->num_faces++;
				fv = 0;
			}
		}
	}

	if (need_skin) {
		for (int ni = 0; ni < sc->node_count; ++ni) {
			fbx_node_t *n = &sc->nodes[ni];
			if (n->geom < 0 || sc->geoms[n->geom].skin_idx < 0)
				continue;
			fbx_skin_t *sk = &sc->skins[sc->geoms[n->geom].skin_idx];
			for (int ci = 0; ci < sk->cluster_count; ++ci) {
				fbx_cluster_t *cl = &sc->clusters[sk->clusters[ci]];
				double         m2b[12];
				if (cl->has_transform)
					memcpy(m2b, cl->transform, sizeof(m2b));
				else if (cl->has_link) {
					double il[12];
					mat_inv_core(il, cl->transform_link, false);
					mat_mul(m2b, il, n->node_to_world);
				}
				else
					mat_id(m2b);
				if (n->has_geo_xform)
					mat_mul(cl->geo_to_bone, m2b, n->geo_to_node);
				else
					memcpy(cl->geo_to_bone, m2b, sizeof(m2b));
			}
		}
	}
}

static float solve_auto_tangent(double pt, double t, double nt, double pv, double v, double nv, float wl, float wr, float bias, uint32_t fl) {
	if ((fl & 0x1000) && fmin(fabs(pv - v), fabs(nv - v)) <= 1e-4)
		return 0.0f;
	double slope = (nv - pv) / (nt - pt);
	if (!(fl & 0x2000)) {
		double sl = (v - pv) / (t - pt), sr = (nv - v) / (nt - t), d = (t - pt) / (nt - pt);
		slope     = slope * 0.5 + (sl * (1.0 - d) + sr * d) * 0.5;
		double bw = fabs((double)bias) / 100.0;
		if (bw > 1e-4)
			slope = slope * (1.0 - bw) + (bias > 0 ? sr : sl) * bw;
	}
	if (fl & 0x4000) {
		double sgn = slope >= 0 ? 1.0 : -1.0, as = fabs(slope), dl = sgn * (v - pv), dr = sgn * (nv - v);
		if (dl <= 0 || dr <= 0)
			return 0.0f;
		double rl = wl * (t - pt), rr = wr * (nt - t);
		if (rl > 1e-9 && as * rl > dl)
			as = dl / rl;
		if (rr > 1e-9 && as * rr > dr)
			as = dr / rr;
		slope = sgn * as;
	}
	return (float)slope;
}

static void bake_curve(const fbx_scene_t *sc, fbx_curve_t *c) {
	if (c->baked)
		return;
	c->baked = true;
	int n    = c->times.count < c->values.count ? c->times.count : c->values.count;
	if (n <= 0)
		return;
	c->num_keys = n;
	c->kt       = (double *)malloc(sizeof(double) * (size_t)n);
	c->kv       = (float *)malloc(sizeof(float) * (size_t)n);
	c->ldx      = (float *)calloc((size_t)n, sizeof(float));
	c->ldy      = (float *)calloc((size_t)n, sizeof(float));
	c->rdx      = (float *)calloc((size_t)n, sizeof(float));
	c->rdy      = (float *)calloc((size_t)n, sizeof(float));
	c->interp   = (uint8_t *)malloc((size_t)n);
	for (int i = 0; i < n; ++i) {
		c->kt[i] = (double)arr_l(sc, &c->times, i) / FBX_KTIME_SEC;
		c->kv[i] = (float)arr_f(sc, &c->values, i);
	}
	bool  ha = c->flags.count > 0 && c->refs.count == c->flags.count && c->attrs.count >= c->refs.count * 4;
	int   ai = 0, rl = ha ? arr_i(sc, &c->refs, 0) : 0;
	float sl = 0.0f, wl = 0.333333f;
	for (int i = 0; i < n; ++i) {
		uint32_t fl = ha ? (uint32_t)arr_i(sc, &c->flags, ai) : 4u;
		float    a0 = ha ? (float)arr_f(sc, &c->attrs, ai * 4) : 0, a1 = ha ? (float)arr_f(sc, &c->attrs, ai * 4 + 1) : 0,
		         a2 = ha ? (float)arr_f(sc, &c->attrs, ai * 4 + 2) : 0;
		float    sr = a0, wr = 0.333333f, nsl = a1, nwl = 0.333333f;
		if (fl & (0x1000000u | 0x2000000u)) {
			uint32_t pw;
			memcpy(&pw, &a2, 4);
			if (fl & 0x1000000u)
				wr = (float)(pw & 0xffffu) * 0.0001f;
			if (fl & 0x2000000u)
				nwl = (float)(pw >> 16) * 0.0001f;
		}
		if (fl & 0x2u) {
			c->interp[i] = (fl & 0x100u) ? INTERP_CONST_NEXT : INTERP_CONST_PREV;
			sr = nsl = 0;
			wr = nwl = 0.333333f;
		}
		else if (fl & 0x8u) {
			c->interp[i] = INTERP_CUBIC;
			if (!(fl & 0x400u)) {
				if (i > 0 && i + 1 < n && c->kt[i] > c->kt[i - 1] && c->kt[i + 1] > c->kt[i])
					sl = sr = solve_auto_tangent(c->kt[i - 1], c->kt[i], c->kt[i + 1], c->kv[i - 1], c->kv[i], c->kv[i + 1], wl, wr, sr, fl);
				else if (i > 0 && c->kt[i] > c->kt[i - 1])
					sl = sr = (fl & 0x4000u) ? 0.0f : (float)((c->kv[i] - c->kv[i - 1]) / (c->kt[i] - c->kt[i - 1]));
				else if (i + 1 < n && c->kt[i + 1] > c->kt[i])
					sl = sr = (fl & 0x4000u) ? 0.0f : (float)((c->kv[i + 1] - c->kv[i]) / (c->kt[i + 1] - c->kt[i]));
				else
					sl = sr = 0;
			}
		}
		else {
			c->interp[i] = INTERP_LINEAR;
			wr = nwl = 0.333333f;
			sr = nsl = (i + 1 < n && c->kt[i + 1] > c->kt[i]) ? (float)((c->kv[i + 1] - c->kv[i]) / (c->kt[i + 1] - c->kt[i])) : 0;
		}
		if (i > 0 && c->kt[i] > c->kt[i - 1]) {
			c->ldx[i] = (float)(wl * (c->kt[i] - c->kt[i - 1]));
			c->ldy[i] = c->ldx[i] * sl;
		}
		if (i + 1 < n && c->kt[i + 1] > c->kt[i]) {
			c->rdx[i] = (float)(wr * (c->kt[i + 1] - c->kt[i]));
			c->rdy[i] = c->rdx[i] * sr;
		}
		sl = nsl;
		wl = nwl;
		if (ha && --rl <= 0 && ai + 1 < c->refs.count)
			rl = arr_i(sc, &c->refs, ++ai);
	}
}

static double eval_curve(fbx_curve_t *c, double time, double def) {
	int n = c->num_keys;
	if (n == 0)
		return def;
	if (n == 1 || time <= c->kt[0])
		return c->kv[0];
	if (time >= c->kt[n - 1])
		return c->kv[n - 1];
	int i = c->cursor;
	if (i < 0 || i >= n - 1 || time < c->kt[i]) {
		int lo = 0, hi = n - 1;
		while (lo + 1 < hi) {
			int m = (lo + hi) >> 1;
			if (c->kt[m] <= time)
				lo = m;
			else
				hi = m;
		}
		i = lo;
	}
	else
		while (i + 1 < n - 1 && c->kt[i + 1] <= time)
			i++;
	c->cursor = i;
	if (c->kt[i] == time || c->interp[i] == INTERP_CONST_PREV)
		return c->kv[i];
	if (c->interp[i] == INTERP_CONST_NEXT)
		return c->kv[i + 1];
	double rdt = 1.0 / (c->kt[i + 1] - c->kt[i]), t = (time - c->kt[i]) * rdt;
	if (c->interp[i] == INTERP_LINEAR)
		return c->kv[i] * (1.0 - t) + c->kv[i + 1] * t;
	double x1 = c->rdx[i] * rdt, x2 = 1.0 - c->ldx[i + 1] * rdt, u = t;
	if (fabs(x1 - 1.0 / 3.0) > 1e-4 || fabs(x2 - 2.0 / 3.0) > 1e-4) {
		double a = 1 - 3 * x2 + 3 * x1, b = 3 * x2 - 6 * x1, d = 3 * x1;
		for (int it = 0; it < 6; ++it) {
			double err = ((a * u + b) * u + d) * u - t, der = (3 * a * u + 2 * b) * u + d;
			if (fabs(err) < 1e-7 || fabs(der) < 1e-9)
				break;
			u -= err / der;
		}
		u = u < 0 ? 0 : u > 1 ? 1 : u;
	}
	double om = 1 - u, y0 = c->kv[i], y3 = c->kv[i + 1];
	return om * om * om * y0 + 3 * (om * om * u * (y0 + c->rdy[i]) + om * u * u * (y3 - c->ldy[i + 1])) + u * u * u * y3;
}

static void eval_cnode(fbx_scene_t *sc, int cni, double time, double out[3]) {
	fbx_cnode_t *cn = &sc->cnodes[cni];
	for (int k = 0; k < 3; ++k) {
		if (cn->curves[k] >= 0) {
			bake_curve(sc, &sc->curves[cn->curves[k]]);
			out[k] = eval_curve(&sc->curves[cn->curves[k]], time, cn->def[k]);
		}
		else
			out[k] = cn->def[k];
	}
}

// ---- Geometry Helpers ----

static inline int layer_idx(const fbx_scene_t *sc, const fbx_layer_t *l, int cp, int pv, int fi) {
	int ri = (l->map == MAP_VERT) ? cp : (l->map == MAP_POLY_VERT) ? pv : (l->map == MAP_POLY) ? fi : 0;
	if (!l->indexed)
		return ri;
	const fbx_arr_t *ia = l->idx.count > 0 ? &l->idx : &l->data;
	return (ri >= 0 && ri < ia->count) ? arr_i(sc, ia, ri) : -1;
}

static inline void read_vec(const fbx_scene_t *sc, const fbx_arr_t *a, int idx, int comps, float *out) {
	int off = idx * comps;
	if (idx < 0 || off + comps > a->count) {
		memset(out, 0, sizeof(float) * (size_t)comps);
		return;
	}
	const void *p = arr_ptr(sc, a);
	if (a->type == 'd') {
		for (int k = 0; k < comps; ++k)
			out[k] = (float)rd_f64_u(p, off + k);
	}
	else {
		for (int k = 0; k < comps; ++k)
			out[k] = rd_f32_u(p, off + k);
	}
}

static void face_flat_normal(const fbx_scene_t *sc, const fbx_geom_t *g, const void *pvi, int fstart, int flen, float out[3]) {
	double nx = 0, ny = 0, nz = 0;
	for (int i = 0; i < flen; ++i) {
		int i0 = rd_i32_u(pvi, fstart + i), i1 = rd_i32_u(pvi, fstart + ((i + 1) % flen));
		if (i0 < 0)
			i0 = ~i0;
		if (i1 < 0)
			i1 = ~i1;
		float p0[3], p1[3];
		read_vec(sc, &g->verts, i0, 3, p0);
		read_vec(sc, &g->verts, i1, 3, p1);
		nx += (double)(p0[1] - p1[1]) * (double)(p0[2] + p1[2]);
		ny += (double)(p0[2] - p1[2]) * (double)(p0[0] + p1[0]);
		nz += (double)(p0[0] - p1[0]) * (double)(p0[1] + p1[1]);
	}
	double l = sqrt(nx * nx + ny * ny + nz * nz);
	if (l > 1e-12) {
		out[0] = (float)(nx / l);
		out[1] = (float)(ny / l);
		out[2] = (float)(nz / l);
	}
	else {
		out[0] = 0;
		out[1] = 0;
		out[2] = 1;
	}
}

static int triangulate_face(const fbx_scene_t *sc, const fbx_geom_t *g, const float *cp_f, int nverts, const void *pvi, int fstart, int flen, uint32_t *out) {
	if (flen == 3) {
		out[0] = (uint32_t)fstart;
		out[1] = (uint32_t)(fstart + 1);
		out[2] = (uint32_t)(fstart + 2);
		return 1;
	}
	if (flen == 4) {
		uint32_t     i0 = (uint32_t)fstart, i1 = i0 + 1, i2 = i0 + 2, i3 = i0 + 3;
		int          p0 = rd_i32_u(pvi, (int)i0), p1 = rd_i32_u(pvi, (int)i1), p2 = rd_i32_u(pvi, (int)i2), p3 = rd_i32_u(pvi, (int)i3);
		int          c0 = p0 < 0 ? ~p0 : p0, c1 = p1 < 0 ? ~p1 : p1, c2 = p2 < 0 ? ~p2 : p2, c3 = p3 < 0 ? ~p3 : p3;
		float        t0[3], t1[3], t2[3], t3[3];
		const float *v0, *v1, *v2, *v3;
		if (cp_f && c0 >= 0 && c0 < nverts && c1 >= 0 && c1 < nverts && c2 >= 0 && c2 < nverts && c3 >= 0 && c3 < nverts) {
			v0 = cp_f + c0 * 3;
			v1 = cp_f + c1 * 3;
			v2 = cp_f + c2 * 3;
			v3 = cp_f + c3 * 3;
		}
		else {
			read_vec(sc, &g->verts, c0, 3, t0);
			read_vec(sc, &g->verts, c1, 3, t1);
			read_vec(sc, &g->verts, c2, 3, t2);
			read_vec(sc, &g->verts, c3, 3, t3);
			v0 = t0;
			v1 = t1;
			v2 = t2;
			v3 = t3;
		}
		float ax = v2[0] - v0[0], ay = v2[1] - v0[1], az = v2[2] - v0[2], bx = v3[0] - v1[0], by = v3[1] - v1[1], bz = v3[2] - v1[2];
		float e0x = v1[0] - v0[0], e0y = v1[1] - v0[1], e0z = v1[2] - v0[2], e3x = v0[0] - v3[0], e3y = v0[1] - v3[1], e3z = v0[2] - v3[2];
		float e1x = v2[0] - v1[0], e1y = v2[1] - v1[1], e1z = v2[2] - v1[2];
		float na1x = ay * e0z - az * e0y, na1y = az * e0x - ax * e0z, na1z = ax * e0y - ay * e0x;
		float na3x = ay * e3z - az * e3y, na3y = az * e3x - ax * e3z, na3z = ax * e3y - ay * e3x;
		float nb0x = by * e0z - bz * e0y, nb0y = bz * e0x - bx * e0z, nb0z = bx * e0y - by * e0x;
		float nb2x = by * e1z - bz * e1y, nb2y = bz * e1x - bx * e1z, nb2z = bx * e1y - by * e1x;
		float dna = na1x * na3x + na1y * na3y + na1z * na3z, dnb = nb0x * nb2x + nb0y * nb2y + nb0z * nb2z;
		bool  sa = (ax * ax + ay * ay + az * az) <= (bx * bx + by * by + bz * bz);
		if (dna < 0 || dnb < 0)
			sa = dna >= dnb;
		if (sa) {
			out[0] = i0;
			out[1] = i1;
			out[2] = i2;
			out[3] = i2;
			out[4] = i3;
			out[5] = i0;
		}
		else {
			out[0] = i1;
			out[1] = i2;
			out[2] = i3;
			out[3] = i3;
			out[4] = i0;
			out[5] = i1;
		}
		return 2;
	}
	float  spts[64 * 3], *pts = flen <= 64 ? spts : (float *)malloc(sizeof(float) * (size_t)flen * 3);
	int    srem[64], *rem     = flen <= 64 ? srem : (int *)malloc(sizeof(int) * (size_t)flen);
	double nx = 0, ny = 0, nz = 0;
	for (int i = 0; i < flen; ++i) {
		int vi = rd_i32_u(pvi, fstart + i);
		if (vi < 0)
			vi = ~vi;
		read_vec(sc, &g->verts, vi, 3, &pts[i * 3]);
		rem[i] = i;
	}
	for (int i = 0; i < flen; ++i) {
		const float *p0 = &pts[i * 3], *p1 = &pts[((i + 1) % flen) * 3];
		nx += (p0[1] - p1[1]) * (p0[2] + p1[2]);
		ny += (p0[2] - p1[2]) * (p0[0] + p1[0]);
		nz += (p0[0] - p1[0]) * (p0[1] + p1[1]);
	}
	int    ax0 = 0, ax1 = 1;
	double sgn = nz >= 0 ? 1.0 : -1.0;
	if (fabs(nx) >= fabs(ny) && fabs(nx) >= fabs(nz)) {
		ax0 = 1;
		ax1 = 2;
		sgn = nx >= 0 ? 1.0 : -1.0;
	}
	else if (fabs(ny) >= fabs(nx) && fabs(ny) >= fabs(nz)) {
		ax0 = 2;
		ax1 = 0;
		sgn = ny >= 0 ? 1.0 : -1.0;
	}
	int rn = flen, nt = 0;
	while (rn > 3) {
		int best = -1;
		for (int i = 0; i < rn; ++i) {
			int    a = rem[(i + rn - 1) % rn], b = rem[i], c = rem[(i + 1) % rn];
			double ax = pts[a * 3 + ax0], ay = pts[a * 3 + ax1], bx = pts[b * 3 + ax0], by = pts[b * 3 + ax1], cx = pts[c * 3 + ax0], cy = pts[c * 3 + ax1];
			if (((bx - ax) * (cy - ay) - (by - ay) * (cx - ax)) * sgn <= 1e-12)
				continue;
			bool inside = false;
			for (int j = 0; j < rn; ++j) {
				int d = rem[j];
				if (d == a || d == b || d == c)
					continue;
				double dx = pts[d * 3 + ax0], dy = pts[d * 3 + ax1];
				if (((bx - ax) * (dy - ay) - (by - ay) * (dx - ax)) * sgn >= -1e-12 && ((cx - bx) * (dy - by) - (cy - by) * (dx - bx)) * sgn >= -1e-12 &&
				    ((ax - cx) * (dy - cy) - (ay - cy) * (dx - cx)) * sgn >= -1e-12) {
					inside = true;
					break;
				}
			}
			if (!inside) {
				best = i;
				break;
			}
		}
		if (best < 0)
			best = 0;
		out[nt * 3]     = (uint32_t)(fstart + rem[(best + rn - 1) % rn]);
		out[nt * 3 + 1] = (uint32_t)(fstart + rem[best]);
		out[nt * 3 + 2] = (uint32_t)(fstart + rem[(best + 1) % rn]);
		nt++;
		memmove(&rem[best], &rem[best + 1], sizeof(int) * (size_t)(rn - best - 1));
		rn--;
	}
	if (rn == 3) {
		out[nt * 3]     = (uint32_t)(fstart + rem[0]);
		out[nt * 3 + 1] = (uint32_t)(fstart + rem[1]);
		out[nt * 3 + 2] = (uint32_t)(fstart + rem[2]);
		nt++;
	}
	if (flen > 64) {
		free(pts);
		free(rem);
	}
	return nt;
}

// ---- Scene Lifecycle ----

static void fbx_scene_free(fbx_scene_t *sc) {
	if (!sc)
		return;
	for (int i = 0; i < sc->geom_count; ++i) {
		fbx_geom_t *g = &sc->geoms[i];
		arr_free(&g->verts);
		arr_free(&g->pvi);
		arr_free(&g->normal.data);
		arr_free(&g->normal.idx);
		arr_free(&g->color.data);
		arr_free(&g->color.idx);
		arr_free(&g->mat.data);
		arr_free(&g->mat.idx);
		for (int u = 0; u < g->uv_count; ++u) {
			arr_free(&g->uvs[u].data);
			arr_free(&g->uvs[u].idx);
		}
	}
	for (int i = 0; i < sc->node_count; ++i) {
		free(sc->nodes[i].name);
		free(sc->nodes[i].mats);
	}
	for (int i = 0; i < sc->mat_count; ++i)
		free(sc->mats[i].name);
	for (int i = 0; i < sc->skin_count; ++i)
		free(sc->skins[i].clusters);
	for (int i = 0; i < sc->cluster_count; ++i) {
		arr_free(&sc->clusters[i].indices);
		arr_free(&sc->clusters[i].weights);
	}
	for (int i = 0; i < sc->stack_count; ++i)
		free(sc->stacks[i].layers);
	for (int i = 0; i < sc->alayer_count; ++i)
		free(sc->alayers[i].cnodes);
	for (int i = 0; i < sc->curve_count; ++i) {
		fbx_curve_t *c = &sc->curves[i];
		arr_free(&c->times);
		arr_free(&c->values);
		arr_free(&c->flags);
		arr_free(&c->attrs);
		arr_free(&c->refs);
		free(c->kt);
		free(c->kv);
		free(c->ldx);
		free(c->ldy);
		free(c->rdx);
		free(c->rdy);
		free(c->interp);
	}
	free(sc->geoms);
	free(sc->nodes);
	free(sc->mats);
	free(sc->skins);
	free(sc->clusters);
	free(sc->stacks);
	free(sc->alayers);
	free(sc->cnodes);
	free(sc->curves);
	free(sc->conns);
	free(sc->id_map);
	free(sc->topo_order);
	free(sc);
}

static fbx_scene_t *fbx_load(const uint8_t *buf, size_t size, bool need_skin) {
	if (!buf || size < 16)
		return NULL;
	fbx_scene_t *sc = (fbx_scene_t *)calloc(1, sizeof(fbx_scene_t));
	sc->src         = buf;
	sc->src_size    = size;
	sc->time_mode   = 6;
	bool bin        = size >= 27 && memcmp(buf, "Kaydara FBX Binary  \0", 21) == 0;
	if (!(bin ? parse_binary_fbx(sc, buf, size, need_skin) : parse_ascii_fbx(sc, buf, size, need_skin))) {
		fbx_scene_free(sc);
		return NULL;
	}
	resolve_scene(sc, need_skin);
	return sc;
}

// ---- ArmorPaint Mesh Packing & Public API ----

static fbx_scene_t *active_scene      = NULL;
static size_t       active_scene_size = 0;
static bool         active_skinned = false, active_tex1 = false;
static int          current_node = 0, mat_split_count = 0, mat_split_idx = 0;
static raw_mesh_t **mat_split_meshes = NULL;

static void reset_active(void) {
	fbx_scene_free(active_scene);
	active_scene      = NULL;
	active_scene_size = 0;
	active_skinned    = false;
	active_tex1       = false;
	current_node      = 0;
	if (mat_split_meshes) {
		for (int i = mat_split_idx; i < mat_split_count; ++i) {
			raw_mesh_t *m = mat_split_meshes[i];
			if (!m)
				continue;
			if (m->posa) {
				free(m->posa->buffer);
				free(m->posa);
			}
			if (m->nora) {
				free(m->nora->buffer);
				free(m->nora);
			}
			if (m->texa) {
				free(m->texa->buffer);
				free(m->texa);
			}
			if (m->inda) {
				free(m->inda->buffer);
				free(m->inda);
			}
			free(m->name);
			free(m);
		}
		free(mat_split_meshes);
		mat_split_meshes = NULL;
	}
	mat_split_count = mat_split_idx = 0;
}

static inline bool valid_mesh_node(const fbx_scene_t *sc, int ni) {
	return sc->nodes[ni].geom >= 0 && sc->geoms[sc->nodes[ni].geom].num_tris > 0;
}

static inline short pack_i16(float v) {
	return (short)((v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v) * 32767.0f);
}

static i16_array_t *wrap_i16(short *buf, int len) {
	i16_array_t *a = (i16_array_t *)malloc(sizeof(i16_array_t));
	a->buffer      = buf;
	a->length = a->capacity = len;
	return a;
}

static raw_mesh_t *finish_raw(const char *name, short *posa, short *nora, short *texa, short *texa1, short *cola, uint32_t *inda, int vc, float sp) {
	raw_mesh_t *raw = (raw_mesh_t *)calloc(1, sizeof(raw_mesh_t));
	raw->name       = (char *)malloc(strlen(name) + 1);
	strcpy(raw->name, name);
	raw->posa = wrap_i16(posa, vc * 4);
	raw->nora = wrap_i16(nora, vc * 2);
	if (texa)
		raw->texa = wrap_i16(texa, vc * 2);
	if (texa1)
		raw->texa1 = wrap_i16(texa1, vc * 2);
	if (cola)
		raw->cola = wrap_i16(cola, vc * 4);
	raw->inda         = (u32_array_t *)malloc(sizeof(u32_array_t));
	raw->inda->buffer = inda;
	raw->inda->length = raw->inda->capacity = vc;
	raw->scale_pos                          = sp;
	raw->scale_tex                          = 1.0f;
	return raw;
}

static inline void xform_nor_swizzle(const float m[12], const float v[3], float out[3]) {
	float x = m[0] * v[0] + m[3] * v[1] + m[6] * v[2];
	float y = m[1] * v[0] + m[4] * v[1] + m[7] * v[2];
	float z = m[2] * v[0] + m[5] * v[1] + m[8] * v[2];
	float l = sqrtf(x * x + y * y + z * z);
	if (l > 1e-8f) {
		float inv = 1.0f / l;
		x *= inv;
		y *= inv;
		z *= inv;
	}
	out[0] = x;
	out[1] = -z;
	out[2] = y;
}

typedef struct {
	float *data;
	int    count, cap;
} fbuf_t;

static inline void fbuf_push(fbuf_t *b, const float *v, int n) {
	if (b->count + n > b->cap) {
		b->cap  = b->cap ? b->cap * 2 : 768;
		b->data = (float *)realloc(b->data, sizeof(float) * (size_t)b->cap);
	}
	for (int i = 0; i < n; ++i)
		b->data[b->count++] = v[i];
}

static void build_split(fbx_scene_t *sc, bool is_udim) {
	int         max_b = is_udim ? MAX_UDIM_TILES : MAT_SPLIT_MAX, nb = 0, max_fv = 4;
	char       *names[MAX_UDIM_TILES] = {0};
	int         tids[MAX_UDIM_TILES]  = {0};
	fbuf_t      pf[MAX_UDIM_TILES] = {0}, nf[MAX_UDIM_TILES] = {0}, tf[MAX_UDIM_TILES] = {0};
	bool        b_tex[MAX_UDIM_TILES] = {0}, any_tex = false;
	const char *base = "Mesh";
	for (int ni = 0; ni < sc->node_count; ++ni) {
		if (!valid_mesh_node(sc, ni))
			continue;
		if (is_udim && strcmp(base, "Mesh") == 0 && sc->nodes[ni].name[0])
			base = sc->nodes[ni].name;
		fbx_geom_t *g = &sc->geoms[sc->nodes[ni].geom];
		if (g->max_face_verts > max_fv)
			max_fv = g->max_face_verts;
		if (g->uv_count > 0)
			any_tex = true;
	}
	uint32_t *tidx = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(max_fv - 2) * 3);
	for (int ni = 0; ni < sc->node_count; ++ni) {
		if (!valid_mesh_node(sc, ni))
			continue;
		fbx_node_t *n = &sc->nodes[ni];
		fbx_geom_t *g = &sc->geoms[n->geom];
		double      nm_d[12];
		node_normal_mat(n, nm_d);
		float g2w[12], nmat[12];
		for (int k = 0; k < 12; ++k) {
			g2w[k]  = (float)n->geo_to_world[k];
			nmat[k] = (float)nm_d[k];
		}
		bool        has_tex = g->uv_count > 0, has_nor = g->normal.map != MAP_NONE && g->normal.data.count >= 3;
		const void *pvi = arr_ptr(sc, &g->pvi);
		for (int k = 0, fs = 0, fi = 0; k < g->pvi.count; ++k) {
			if (rd_i32_u(pvi, k) >= 0)
				continue;
			int flen = k - fs + 1;
			if (flen >= 3) {
				int   nt = triangulate_face(sc, g, NULL, 0, pvi, fs, flen, tidx), mat_b = -1;
				float fn[3] = {0, 0, 1};
				if (!has_nor)
					face_flat_normal(sc, g, pvi, fs, flen, fn);
				if (!is_udim) {
					int         mi = (g->mat.map != MAP_NONE && g->mat.data.count > 0) ? layer_idx(sc, &g->mat, 0, fs, fi) : 0;
					const char *mn = (mi >= 0 && mi < n->mat_count) ? sc->mats[n->mats[mi]].name : n->name;
					for (int b = 0; b < nb; ++b)
						if (strcmp(names[b], mn) == 0) {
							mat_b = b;
							break;
						}
					if (mat_b < 0 && nb < max_b) {
						mat_b        = nb++;
						names[mat_b] = (char *)malloc(strlen(mn) + 1);
						strcpy(names[mat_b], mn);
					}
				}
				for (int tri = 0; tri < nt; ++tri) {
					int b = mat_b, tu = 0, tv = 0;
					if (is_udim) {
						if (has_tex) {
							float uvs[3][2];
							for (int v = 0; v < 3; ++v) {
								uint32_t a    = tidx[tri * 3 + v];
								int      pv_i = rd_i32_u(pvi, (int)a), cp = pv_i < 0 ? ~pv_i : pv_i;
								read_vec(sc, &g->uvs[0].data, layer_idx(sc, &g->uvs[0], cp, (int)a, fi), 2, uvs[v]);
							}
							tu = (int)((uvs[0][0] + uvs[1][0] + uvs[2][0]) / 3.0f);
							tv = (int)((uvs[0][1] + uvs[1][1] + uvs[2][1]) / 3.0f);
						}
						int tid = 1000 + tv * 10 + tu + 1;
						for (int t = 0; t < nb; ++t)
							if (tids[t] == tid) {
								b = t;
								break;
							}
						if (b < 0 && nb < max_b) {
							b       = nb++;
							tids[b] = tid;
						}
					}
					if (b < 0)
						continue;
					if (has_tex)
						b_tex[b] = true;
					for (int vi = 0; vi < 3; ++vi) {
						uint32_t pv   = tidx[tri * 3 + vi];
						int      pv_i = rd_i32_u(pvi, (int)pv), cp = pv_i < 0 ? ~pv_i : pv_i;
						float    vp[3], vn[3], op[3], on[3], uv[2] = {0, 0};
						read_vec(sc, &g->verts, cp, 3, vp);
						op[0] = g2w[0] * vp[0] + g2w[3] * vp[1] + g2w[6] * vp[2] + g2w[9];
						op[1] = -(g2w[2] * vp[0] + g2w[5] * vp[1] + g2w[8] * vp[2] + g2w[11]);
						op[2] = g2w[1] * vp[0] + g2w[4] * vp[1] + g2w[7] * vp[2] + g2w[10];
						if (has_nor)
							read_vec(sc, &g->normal.data, layer_idx(sc, &g->normal, cp, (int)pv, fi), 3, vn);
						else
							memcpy(vn, fn, sizeof(vn));
						xform_nor_swizzle(nmat, vn, on);
						fbuf_push(&pf[b], op, 3);
						fbuf_push(&nf[b], on, 3);
						if (any_tex) {
							if (has_tex) {
								read_vec(sc, &g->uvs[0].data, layer_idx(sc, &g->uvs[0], cp, (int)pv, fi), 2, uv);
								uv[0] -= (float)tu;
								uv[1] -= (float)tv;
							}
							fbuf_push(&tf[b], uv, 2);
						}
					}
				}
			}
			fi++;
			fs = k + 1;
		}
	}
	free(tidx);

	mat_split_meshes = (raw_mesh_t **)malloc(sizeof(raw_mesh_t *) * (size_t)(nb > 0 ? nb : 1));
	mat_split_count  = nb;
	mat_split_idx    = 0;
	for (int b = 0; b < nb; ++b) {
		int   vc = pf[b].count / 3;
		float sp = 0;
		for (int i = 0; i < pf[b].count; ++i) {
			float f = fabsf(pf[b].data[i]);
			if (f > sp)
				sp = f;
		}
		if (sp == 0)
			sp = 1;
		float     inv  = 32767.0f / sp;
		short    *posa = (short *)malloc(sizeof(short) * (size_t)vc * 4), *nora = (short *)malloc(sizeof(short) * (size_t)vc * 2), *texa = NULL;
		uint32_t *inda = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)vc);
		for (int i = 0; i < vc; ++i) {
			posa[i * 4]     = (short)(pf[b].data[i * 3] * inv);
			posa[i * 4 + 1] = (short)(pf[b].data[i * 3 + 1] * inv);
			posa[i * 4 + 2] = (short)(pf[b].data[i * 3 + 2] * inv);
			posa[i * 4 + 3] = pack_i16(nf[b].data[i * 3 + 2]);
			nora[i * 2]     = pack_i16(nf[b].data[i * 3]);
			nora[i * 2 + 1] = pack_i16(nf[b].data[i * 3 + 1]);
			inda[i]         = (uint32_t)i;
		}
		if (b_tex[b]) {
			texa = (short *)malloc(sizeof(short) * (size_t)vc * 2);
			for (int i = 0; i < vc; ++i) {
				texa[i * 2]     = pack_i16(tf[b].data[i * 2]);
				texa[i * 2 + 1] = pack_i16(1.0f - tf[b].data[i * 2 + 1]);
			}
		}
		char tn[256];
		if (is_udim)
			snprintf(tn, sizeof(tn), "%s.%d", base, tids[b]);
		mat_split_meshes[b] = finish_raw(is_udim ? tn : names[b], posa, nora, texa, NULL, NULL, inda, vc, sp);
		free(names[b]);
		free(pf[b].data);
		free(nf[b].data);
		free(tf[b].data);
	}
}

static raw_mesh_t *build_node_mesh(fbx_scene_t *sc, int ni, bool force_tex, bool force_col) {
	fbx_node_t *n       = &sc->nodes[ni];
	fbx_geom_t *g       = &sc->geoms[n->geom];
	bool        has_tex = g->uv_count > 0, has_tex1 = active_tex1 && g->uv_count > 1;
	bool        has_col = g->color.map != MAP_NONE && g->color.data.count >= 4, has_nor = g->normal.map != MAP_NONE && g->normal.data.count >= 3;

	double nm_d[12];
	node_normal_mat(n, nm_d);
	float g2w[12], nmat[12];
	for (int k = 0; k < 12; ++k) {
		g2w[k]  = (float)n->geo_to_world[k];
		nmat[k] = (float)nm_d[k];
	}

	// Pre-transform control points once (6x fewer transforms on quad/tri meshes)
	int         nv   = g->verts.count / 3;
	float      *cp_f = (float *)malloc(sizeof(float) * (size_t)nv * 3), sp = 0.0f;
	float      *cp_raw = (float *)malloc(sizeof(float) * (size_t)nv * 3);
	const void *vp_raw = arr_ptr(sc, &g->verts);
	bool        is_f64 = g->verts.type == 'd';
	for (int i = 0; i < nv; ++i) {
		float vx          = is_f64 ? (float)rd_f64_u(vp_raw, i * 3) : rd_f32_u(vp_raw, i * 3);
		float vy          = is_f64 ? (float)rd_f64_u(vp_raw, i * 3 + 1) : rd_f32_u(vp_raw, i * 3 + 1);
		float vz          = is_f64 ? (float)rd_f64_u(vp_raw, i * 3 + 2) : rd_f32_u(vp_raw, i * 3 + 2);
		cp_raw[i * 3]     = vx;
		cp_raw[i * 3 + 1] = vy;
		cp_raw[i * 3 + 2] = vz;
		float x           = g2w[0] * vx + g2w[3] * vy + g2w[6] * vz + g2w[9];
		float y           = -(g2w[2] * vx + g2w[5] * vy + g2w[8] * vz + g2w[11]);
		float z           = g2w[1] * vx + g2w[4] * vy + g2w[7] * vz + g2w[10];
		cp_f[i * 3]       = x;
		cp_f[i * 3 + 1]   = y;
		cp_f[i * 3 + 2]   = z;
		float ax = fabsf(x), ay = fabsf(y), az = fabsf(z);
		if (ax > sp)
			sp = ax;
		if (ay > sp)
			sp = ay;
		if (az > sp)
			sp = az;
	}
	if (sp == 0.0f)
		sp = 1.0f;
	float  inv_sp = 32767.0f / sp;
	short *cp_p16 = (short *)malloc(sizeof(short) * (size_t)nv * 3), *cp_n16 = NULL, *cp_t16 = NULL;
	for (int i = 0; i < nv * 3; ++i)
		cp_p16[i] = (short)(cp_f[i] * inv_sp);
	free(cp_f);

	if (has_nor && g->normal.map == MAP_VERT && !g->normal.indexed && g->normal.data.count >= nv * 3) {
		cp_n16 = (short *)malloc(sizeof(short) * (size_t)nv * 3);
		for (int i = 0; i < nv; ++i) {
			float vn[3], on[3];
			read_vec(sc, &g->normal.data, i, 3, vn);
			xform_nor_swizzle(nmat, vn, on);
			cp_n16[i * 3]     = pack_i16(on[0]);
			cp_n16[i * 3 + 1] = pack_i16(on[1]);
			cp_n16[i * 3 + 2] = pack_i16(on[2]);
		}
	}
	if (has_tex && g->uvs[0].map == MAP_VERT && !g->uvs[0].indexed && g->uvs[0].data.count >= nv * 2) {
		cp_t16 = (short *)malloc(sizeof(short) * (size_t)nv * 2);
		for (int i = 0; i < nv; ++i) {
			float uv[2];
			read_vec(sc, &g->uvs[0].data, i, 2, uv);
			cp_t16[i * 2]     = pack_i16(uv[0]);
			cp_t16[i * 2 + 1] = pack_i16(1.0f - uv[1]);
		}
	}

	int         vc = g->num_tris * 3, o = 0;
	short      *posa = (short *)malloc(sizeof(short) * (size_t)vc * 4), *nora = (short *)malloc(sizeof(short) * (size_t)vc * 2);
	short      *texa  = (has_tex || force_tex) ? (short *)calloc((size_t)vc * 2, sizeof(short)) : NULL;
	short      *texa1 = has_tex1 ? (short *)calloc((size_t)vc * 2, sizeof(short)) : NULL;
	short      *cola  = (has_col || force_col) ? (short *)calloc((size_t)vc * 4, sizeof(short)) : NULL;
	uint32_t   *inda  = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)vc);
	uint32_t   *tidx  = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(g->max_face_verts - 2) * 3);
	const void *pvi   = arr_ptr(sc, &g->pvi);

	for (int k = 0, fs = 0, fi = 0; k < g->pvi.count; ++k) {
		if (rd_i32_u(pvi, k) >= 0)
			continue;
		int flen = k - fs + 1;
		if (flen >= 3) {
			int   nt        = triangulate_face(sc, g, cp_raw, nv, pvi, fs, flen, tidx);
			short flat_n[3] = {0, 0, 32767};
			if (!has_nor) {
				float fn[3], on[3];
				face_flat_normal(sc, g, pvi, fs, flen, fn);
				xform_nor_swizzle(nmat, fn, on);
				flat_n[0] = pack_i16(on[0]);
				flat_n[1] = pack_i16(on[1]);
				flat_n[2] = pack_i16(on[2]);
			}
			for (int vi = 0; vi < nt * 3; ++vi, ++o) {
				uint32_t pv   = tidx[vi];
				int      pv_i = rd_i32_u(pvi, (int)pv), cp = pv_i < 0 ? ~pv_i : pv_i;
				if (cp >= 0 && cp < nv) {
					posa[o * 4]     = cp_p16[cp * 3];
					posa[o * 4 + 1] = cp_p16[cp * 3 + 1];
					posa[o * 4 + 2] = cp_p16[cp * 3 + 2];
				}
				else
					posa[o * 4] = posa[o * 4 + 1] = posa[o * 4 + 2] = 0;
				if (cp_n16 && cp >= 0 && cp < nv) {
					nora[o * 2]     = cp_n16[cp * 3];
					nora[o * 2 + 1] = cp_n16[cp * 3 + 1];
					posa[o * 4 + 3] = cp_n16[cp * 3 + 2];
				}
				else if (!has_nor) {
					nora[o * 2]     = flat_n[0];
					nora[o * 2 + 1] = flat_n[1];
					posa[o * 4 + 3] = flat_n[2];
				}
				else {
					float vn[3], on[3];
					read_vec(sc, &g->normal.data, layer_idx(sc, &g->normal, cp, (int)pv, fi), 3, vn);
					xform_nor_swizzle(nmat, vn, on);
					nora[o * 2]     = pack_i16(on[0]);
					nora[o * 2 + 1] = pack_i16(on[1]);
					posa[o * 4 + 3] = pack_i16(on[2]);
				}
				if (cp_t16 && cp >= 0 && cp < nv) {
					texa[o * 2]     = cp_t16[cp * 2];
					texa[o * 2 + 1] = cp_t16[cp * 2 + 1];
				}
				else if (has_tex) {
					float uv[2];
					read_vec(sc, &g->uvs[0].data, layer_idx(sc, &g->uvs[0], cp, (int)pv, fi), 2, uv);
					texa[o * 2]     = pack_i16(uv[0]);
					texa[o * 2 + 1] = pack_i16(1.0f - uv[1]);
				}
				else if (force_tex) {
					texa[o * 2]     = 0;
					texa[o * 2 + 1] = 32767;
				}
				if (has_tex1) {
					float uv[2];
					read_vec(sc, &g->uvs[1].data, layer_idx(sc, &g->uvs[1], cp, (int)pv, fi), 2, uv);
					texa1[o * 2]     = pack_i16(uv[0]);
					texa1[o * 2 + 1] = pack_i16(1.0f - uv[1]);
				}
				if (has_col) {
					float c4[4];
					read_vec(sc, &g->color.data, layer_idx(sc, &g->color, cp, (int)pv, fi), 4, c4);
					for (int c = 0; c < 4; ++c)
						cola[o * 4 + c] = pack_i16(c4[c]);
				}
				inda[o] = (uint32_t)o;
			}
		}
		fi++;
		fs = k + 1;
	}
	free(tidx);
	free(cp_raw);
	free(cp_p16);
	free(cp_n16);
	free(cp_t16);
	return finish_raw(n->name, posa, nora, texa, texa1, cola, inda, o, sp);
}

void *io_fbx_parse(char *buf, size_t size) {
	if (active_scene != NULL && (active_scene_size != size || active_skinned))
		reset_active();
	if (active_scene == NULL) {
		active_scene = fbx_load((const uint8_t *)buf, size, false);
		if (!active_scene)
			return NULL;
		active_scene_size = size;
		active_skinned    = false;
		current_node      = 0;
		active_tex1       = true;
		bool any_mesh     = false;
		for (int i = 0; i < active_scene->node_count; ++i)
			if (valid_mesh_node(active_scene, i)) {
				any_mesh = true;
				if (active_scene->geoms[active_scene->nodes[i].geom].uv_count < 2)
					active_tex1 = false;
			}
		if (!any_mesh) {
			reset_active();
			return NULL;
		}
		if (plugins_split_by == 1 || plugins_split_by == 2)
			build_split(active_scene, plugins_split_by == 2);
	}
	else
		active_scene->src = (const uint8_t *)buf;

	if (plugins_split_by == 1 || plugins_split_by == 2) {
		if (mat_split_idx >= mat_split_count) {
			reset_active();
			return NULL;
		}
		raw_mesh_t *raw = mat_split_meshes[mat_split_idx++];
		raw->has_next   = (mat_split_idx < mat_split_count);
		if (!raw->has_next)
			reset_active();
		return raw;
	}

	bool f_uv = false, f_nuv = false, f_col = false, f_ncol = false;
	for (int i = 0; i < active_scene->node_count; ++i) {
		if (!valid_mesh_node(active_scene, i))
			continue;
		fbx_geom_t *g = &active_scene->geoms[active_scene->nodes[i].geom];
		if (g->uv_count > 0)
			f_uv = true;
		else
			f_nuv = true;
		if (g->color.map != MAP_NONE && g->color.data.count >= 4)
			f_col = true;
		else
			f_ncol = true;
	}
	raw_mesh_t *raw = NULL;
	for (; current_node < active_scene->node_count; ++current_node)
		if (valid_mesh_node(active_scene, current_node)) {
			raw = build_node_mesh(active_scene, current_node, f_uv && f_nuv, f_col && f_ncol);
			break;
		}
	current_node++;
	bool has_next = false;
	for (int i = current_node; i < active_scene->node_count; ++i)
		if (valid_mesh_node(active_scene, i)) {
			has_next = true;
			break;
		}
	if (!has_next)
		reset_active();
	if (!raw)
		return NULL;
	raw->has_next = has_next;
	return raw;
}

static void fbx_skin_mat(const double m[12], float *out) {
	static const int   src[3] = {0, 2, 1};
	static const float sgn[3] = {1.0f, -1.0f, 1.0f};
	for (int r = 0; r < 3; ++r)
		for (int c = 0; c < 4; ++c)
			out[r * 4 + c] = sgn[r] * (float)m[c * 3 + src[r]];
}

void *io_fbx_parse_skinned(char *buf, size_t size) {
	if (active_scene != NULL && (active_scene_size != size || !active_skinned))
		reset_active();
	if (active_scene == NULL) {
		active_scene = fbx_load((const uint8_t *)buf, size, true);
		if (!active_scene)
			return NULL;
		active_scene_size = size;
		active_skinned    = true;
		current_node      = 0;
	}
	else
		active_scene->src = (const uint8_t *)buf;

	fbx_scene_t *sc = active_scene;
	int          mi = -1;
	for (; current_node < sc->node_count; ++current_node)
		if (valid_mesh_node(sc, current_node)) {
			mi = current_node;
			break;
		}
	current_node++;
	bool has_next = false;
	for (int i = current_node; i < sc->node_count; ++i)
		if (valid_mesh_node(sc, i)) {
			has_next = true;
			break;
		}

	raw_mesh_t *raw = NULL;
	if (mi >= 0) {
		fbx_node_t *mn       = &sc->nodes[mi];
		fbx_geom_t *g        = &sc->geoms[mn->geom];
		fbx_skin_t *skin     = g->skin_idx >= 0 ? &sc->skins[g->skin_idx] : NULL;
		int         clusters = skin ? skin->cluster_count : 0, jc = clusters + 1, nv = g->verts.count / 3;
		bool        has_nor = g->normal.map != MAP_NONE && g->normal.data.count >= 3, has_tex = g->uv_count > 0;

		uint16_t *cp_j = (uint16_t *)calloc((size_t)nv * 4, sizeof(uint16_t));
		float    *cp_w = (float *)calloc((size_t)nv * 4, sizeof(float));
		if (skin) {
			for (int c = 0; c < clusters; ++c) {
				fbx_cluster_t *cl  = &sc->clusters[skin->clusters[c]];
				int            cnt = cl->indices.count < cl->weights.count ? cl->indices.count : cl->weights.count;
				for (int k = 0; k < cnt; ++k) {
					int   vi = arr_i(sc, &cl->indices, k);
					float w  = (float)arr_f(sc, &cl->weights, k);
					if (vi < 0 || vi >= nv || w <= 0.0f)
						continue;
					float    *ws = &cp_w[vi * 4];
					uint16_t *js = &cp_j[vi * 4];
					for (int sl = 0; sl < 4; ++sl) {
						if (w > ws[sl]) {
							for (int sh = 3; sh > sl; --sh) {
								ws[sh] = ws[sh - 1];
								js[sh] = js[sh - 1];
							}
							ws[sl] = w;
							js[sl] = (uint16_t)c;
							break;
						}
					}
				}
			}
		}
		for (int vi = 0; vi < nv; ++vi) {
			float *ws = &cp_w[vi * 4], sum = ws[0] + ws[1] + ws[2] + ws[3];
			if (sum > 0.0f) {
				float inv = 1.0f / sum;
				for (int k = 0; k < 4; ++k)
					ws[k] *= inv;
			}
			else {
				cp_j[vi * 4] = (uint16_t)clusters;
				ws[0]        = 1.0f;
			}
		}

		// Pre-unpack control point positions for fast quad triangulation & vertex writes
		float *cp_p = (float *)malloc(sizeof(float) * (size_t)nv * 3);
		for (int i = 0; i < nv; ++i)
			read_vec(sc, &g->verts, i, 3, &cp_p[i * 3]);

		int         vc = g->num_tris * 3, o = 0;
		float      *pos = (float *)malloc(sizeof(float) * (size_t)vc * 3), *nor = (float *)malloc(sizeof(float) * (size_t)vc * 3);
		float      *tex = (float *)calloc((size_t)vc * 2, sizeof(float)), *weights = (float *)malloc(sizeof(float) * (size_t)vc * 4);
		uint16_t   *joints = (uint16_t *)malloc(sizeof(uint16_t) * (size_t)vc * 4);
		uint32_t   *ind = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)vc), *tidx = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(g->max_face_verts - 2) * 3);
		const void *pvi = arr_ptr(sc, &g->pvi);

		for (int k = 0, fs = 0, fi = 0; k < g->pvi.count; ++k) {
			if (rd_i32_u(pvi, k) >= 0)
				continue;
			int flen = k - fs + 1;
			if (flen >= 3) {
				int   nt    = triangulate_face(sc, g, cp_p, nv, pvi, fs, flen, tidx);
				float fn[3] = {0, 0, 1};
				if (!has_nor)
					face_flat_normal(sc, g, pvi, fs, flen, fn);
				for (int vi = 0; vi < nt * 3; ++vi, ++o) {
					uint32_t pv   = tidx[vi];
					int      pv_i = rd_i32_u(pvi, (int)pv), cp = pv_i < 0 ? ~pv_i : pv_i;
					if (cp >= 0 && cp < nv) {
						memcpy(&pos[o * 3], &cp_p[cp * 3], 12);
						memcpy(&joints[o * 4], &cp_j[cp * 4], 8);
						memcpy(&weights[o * 4], &cp_w[cp * 4], 16);
					}
					else {
						pos[o * 3] = pos[o * 3 + 1] = pos[o * 3 + 2] = 0;
						joints[o * 4]                                = (uint16_t)clusters;
						joints[o * 4 + 1] = joints[o * 4 + 2] = joints[o * 4 + 3] = 0;
						weights[o * 4]                                            = 1.0f;
						weights[o * 4 + 1] = weights[o * 4 + 2] = weights[o * 4 + 3] = 0;
					}
					if (has_nor)
						read_vec(sc, &g->normal.data, layer_idx(sc, &g->normal, cp, (int)pv, fi), 3, &nor[o * 3]);
					else
						memcpy(&nor[o * 3], fn, 12);
					if (has_tex) {
						float uv[2];
						read_vec(sc, &g->uvs[0].data, layer_idx(sc, &g->uvs[0], cp, (int)pv, fi), 2, uv);
						tex[o * 2]     = uv[0];
						tex[o * 2 + 1] = 1.0f - uv[1];
					}
					ind[o] = (uint32_t)o;
				}
			}
			fi++;
			fs = k + 1;
		}
		free(tidx);
		free(cp_p);
		free(cp_j);
		free(cp_w);

		fbx_stack_t *as  = sc->stack_count > 0 ? &sc->stacks[0] : NULL;
		double       fps = sc->fps > 0 ? sc->fps : 30.0, begin = 0.0;
		int          fc = 1;
		if (as && (as->has_local || as->has_ref) && as->stop > as->start) {
			begin = (double)as->start / FBX_KTIME_SEC;
			fc    = (int)(((double)as->stop / FBX_KTIME_SEC - begin) * fps + 0.5) + 1;
			if (fc > 10000)
				fc = 10000;
		}
		for (int i = 0; i < sc->curve_count; ++i)
			sc->curves[i].cursor = 0;
		float *mats = (float *)malloc(sizeof(float) * 12 * (size_t)jc * (size_t)fc);
		for (int f = 0; f < fc; ++f) {
			if (as) {
				double time = begin + (double)f / fps;
				for (int ti = 0; ti < sc->node_count; ++ti) {
					int         ni = sc->topo_order[ti];
					fbx_node_t *nd = &sc->nodes[ni];
					double      tv[3], rv[3], sv[3], prev[3], postv[3];
					double     *tp = NULL, *rp = NULL, *sp = NULL, *prep = NULL, *postp = NULL;
					if (nd->anim_cn[0] >= 0) {
						eval_cnode(sc, nd->anim_cn[0], time, tv);
						tp = tv;
					}
					if (nd->anim_cn[1] >= 0) {
						eval_cnode(sc, nd->anim_cn[1], time, rv);
						rp = rv;
					}
					if (nd->anim_cn[2] >= 0) {
						eval_cnode(sc, nd->anim_cn[2], time, sv);
						sp = sv;
					}
					if (nd->anim_cn[3] >= 0) {
						eval_cnode(sc, nd->anim_cn[3], time, prev);
						prep = prev;
					}
					if (nd->anim_cn[4] >= 0) {
						eval_cnode(sc, nd->anim_cn[4], time, postv);
						postp = postv;
					}
					eval_node_world(sc, ni, tp, rp, sp, prep, postp);
				}
			}
			for (int c = 0; c < clusters; ++c) {
				fbx_cluster_t *cl = &sc->clusters[skin->clusters[c]];
				double         m[12];
				if (cl->bone_node >= 0)
					mat_mul(m, sc->nodes[cl->bone_node].node_to_world, cl->geo_to_bone);
				else
					memcpy(m, cl->geo_to_bone, sizeof(m));
				fbx_skin_mat(m, &mats[((size_t)f * (size_t)jc + (size_t)c) * 12]);
			}
			fbx_skin_mat(mn->geo_to_world, &mats[((size_t)f * (size_t)jc + (size_t)clusters) * 12]);
		}
		buffer_t *blob = util_skin_blob_create(mn->name, o, pos, nor, tex, o, ind, joints, weights, jc, fc, mats, NULL, NULL, NULL);
		raw            = util_skin_raw_mesh(blob);
		free(pos);
		free(nor);
		free(tex);
		free(joints);
		free(weights);
		free(ind);
		free(mats);
	}
	if (!has_next)
		reset_active();
	if (!raw)
		return NULL;
	raw->has_next = has_next;
	return raw;
}
