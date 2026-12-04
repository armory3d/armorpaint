#include "../global.h"

// Skinned mesh blob: rest mesh, 4 bone weights per vertex and the skinning matrix of every bone for every frame
// Layout, 4-byte aligned:
//   ops_skin_header_t, name (name_len bytes padded to 4),
//   f32 pos[vc * 3], f32 nor[vc * 3], f32 tex[vc * 2], u32 ind[ic], u16 joints[vc * 4], f32 weights[vc * 4],
//   f32 mats[frames * joints * 12] (3 rows of 4 per bone)
// Trailing bone section:
//   u32 magic, i32 parents[joints], f32 heads[joints * 3], f32 tails[joints * 3] (rest pose, object space)
// Optional trailing bone names section (after BONE):
//   u32 magic ("NAME"), u32 names_len, char names[names_len] (null-separated)

#define OPS_SKIN_MAGIC   0x4e494b53 // "SKIN"
#define OPS_SKIN_VERSION 1
#define OPS_SKIN_BONES   0x454e4f42 // "BONE"
#define OPS_SKIN_NAMES   0x454d414e // "NAME"

static u32 ops_skin_pad4(u32 n) {
	return (n + 3) & ~3u;
}

u32 ops_skin_size(u32 vc, u32 ic, u32 jc, u32 fc, u32 name_len) {
	return sizeof(ops_skin_header_t) + ops_skin_pad4(name_len) + vc * (3 + 3 + 2) * 4 + ic * 4 + vc * 4 * 2 + vc * 4 * 4 + fc * jc * 12 * 4;
}

bool ops_skin_view(buffer_t *blob, ops_skin_view_t *v) {
	if (blob == NULL || blob->length < sizeof(ops_skin_header_t)) {
		return false;
	}
	ops_skin_header_t *h = (ops_skin_header_t *)blob->buffer;
	if (h->magic != OPS_SKIN_MAGIC || h->version != OPS_SKIN_VERSION ||
	    blob->length < ops_skin_size(h->vertex_count, h->index_count, h->joint_count, h->frame_count, h->name_len)) {
		return false;
	}
	u8 *p   = blob->buffer + sizeof(ops_skin_header_t);
	v->h    = h;
	v->name = (char *)p;
	p += ops_skin_pad4(h->name_len);
	v->pos = (f32 *)p;
	p += h->vertex_count * 3 * 4;
	v->nor = (f32 *)p;
	p += h->vertex_count * 3 * 4;
	v->tex = (f32 *)p;
	p += h->vertex_count * 2 * 4;
	v->ind = (u32 *)p;
	p += h->index_count * 4;
	v->joints = (u16 *)p;
	p += h->vertex_count * 4 * 2;
	v->weights = (f32 *)p;
	p += h->vertex_count * 4 * 4;
	v->mats           = (f32 *)p;
	v->parents        = NULL;
	v->heads          = NULL;
	v->tails          = NULL;
	v->bone_names     = NULL;
	v->bone_names_len = 0;
	u32 size          = ops_skin_size(h->vertex_count, h->index_count, h->joint_count, h->frame_count, h->name_len);
	u32 bones_end     = size;
	if (blob->length >= size + 4 + h->joint_count * 7 * 4 && *(u32 *)(blob->buffer + size) == OPS_SKIN_BONES) {
		p          = blob->buffer + size + 4;
		v->parents = (i32 *)p;
		v->heads   = (f32 *)(p + h->joint_count * 4);
		v->tails   = (f32 *)(p + h->joint_count * 4 * 4);
		bones_end  = size + 4 + h->joint_count * 7 * 4;
	}
	if (blob->length >= bones_end + 8 && *(u32 *)(blob->buffer + bones_end) == OPS_SKIN_NAMES) {
		u32 nlen = *(u32 *)(blob->buffer + bones_end + 4);
		if (blob->length >= bones_end + 8 + nlen) {
			v->bone_names     = (char *)(blob->buffer + bones_end + 8);
			v->bone_names_len = nlen;
		}
	}
	return true;
}

i32 ops_skin_frame_count(buffer_t *blob) {
	ops_skin_view_t v;
	return ops_skin_view(blob, &v) ? (i32)v.h->frame_count : 0;
}

i32 ops_skin_find_bone(buffer_t *blob, char *name) {
	ops_skin_view_t v;
	if (name == NULL || !ops_skin_view(blob, &v) || v.bone_names == NULL) {
		return -1;
	}
	u32 off = 0;
	for (u32 j = 0; j < v.h->joint_count && off < v.bone_names_len; ++j) {
		char *bn  = v.bone_names + off;
		u32   len = 0;
		while (off + len < v.bone_names_len && bn[len] != '\0') {
			++len;
		}
		if (off + len < v.bone_names_len && strcmp(bn, name) == 0) {
			return (i32)j;
		}
		off += len + 1;
	}
	return -1;
}

static f32 *ops_skin_posed_mats     = NULL;
static u32  ops_skin_posed_mats_cap = 0;

static f32 *ops_skin_eval_mats(ops_skin_view_t *v, i32 frame, skin_bone_rot_t *rots, i32 rot_count) {
	u32  jc = v->h->joint_count;
	f32 *fm = &v->mats[(size_t)frame * jc * 12];
	if (rot_count <= 0 || rots == NULL || v->parents == NULL || v->heads == NULL || jc == 0) {
		return fm;
	}
	if (ops_skin_posed_mats_cap < jc) {
		free(ops_skin_posed_mats);
		ops_skin_posed_mats     = malloc(sizeof(f32) * 12 * jc);
		ops_skin_posed_mats_cap = jc;
	}
	memcpy(ops_skin_posed_mats, fm, sizeof(f32) * 12 * jc);

	for (i32 ri = 0; ri < rot_count; ++ri) {
		i32 bone = rots[ri].bone;
		f32 ang  = rots[ri].angle;
		if (bone < 0 || (u32)bone >= jc || fabsf(ang) < 1e-6f) {
			continue;
		}
		f32 ux = rots[ri].ax, uy = rots[ri].ay, uz = rots[ri].az;
		f32 ul = sqrtf(ux * ux + uy * uy + uz * uz);
		if (ul < 1e-6f) {
			continue;
		}
		ux /= ul;
		uy /= ul;
		uz /= ul;

		f32 *bm = &ops_skin_posed_mats[bone * 12];
		f32 *bh = &v->heads[bone * 3];
		f32  px = bm[0] * bh[0] + bm[1] * bh[1] + bm[2] * bh[2] + bm[3];
		f32  py = bm[4] * bh[0] + bm[5] * bh[1] + bm[6] * bh[2] + bm[7];
		f32  pz = bm[8] * bh[0] + bm[9] * bh[1] + bm[10] * bh[2] + bm[11];

		f32 c   = cosf(ang);
		f32 s   = sinf(ang);
		f32 t   = 1.0f - c;
		f32 r00 = t * ux * ux + c, r01 = t * ux * uy - s * uz, r02 = t * ux * uz + s * uy;
		f32 r10 = t * ux * uy + s * uz, r11 = t * uy * uy + c, r12 = t * uy * uz - s * ux;
		f32 r20 = t * ux * uz - s * uy, r21 = t * uy * uz + s * ux, r22 = t * uz * uz + c;
		f32 d[12] = {
		    r00, r01, r02, px - (r00 * px + r01 * py + r02 * pz),
		    r10, r11, r12, py - (r10 * px + r11 * py + r12 * pz),
		    r20, r21, r22, pz - (r20 * px + r21 * py + r22 * pz),
		};

		for (u32 j = 0; j < jc; ++j) {
			i32 p = (i32)j;
			u32 s_cnt = 0;
			while (p >= 0 && (u32)p < jc && p != bone && s_cnt++ < jc) {
				p = v->parents[p];
			}
			if (p != bone) {
				continue;
			}
			f32 *m = &ops_skin_posed_mats[j * 12];
			f32  res[12];
			for (i32 r = 0; r < 3; ++r) {
				for (i32 k = 0; k < 4; ++k) {
					res[r * 4 + k] = d[r * 4] * m[k] + d[r * 4 + 1] * m[4 + k] + d[r * 4 + 2] * m[8 + k] + (k == 3 ? d[r * 4 + 3] : 0.0f);
				}
			}
			memcpy(m, res, sizeof(f32) * 12);
		}
	}
	return ops_skin_posed_mats;
}

static void ops_skin_vertex(ops_skin_view_t *v, f32 *fm, i32 i, f32 *op, f32 *on) {
	f32 *p   = &v->pos[i * 3];
	f32 *n   = &v->nor[i * 3];
	f32  sum = 0.0f;
	op[0] = op[1] = op[2] = 0.0f;
	on[0] = on[1] = on[2] = 0.0f;
	for (i32 k = 0; k < 4; ++k) {
		f32 w = v->weights[i * 4 + k];
		u32 j = v->joints[i * 4 + k];
		if (w == 0.0f || j >= v->h->joint_count) {
			continue;
		}
		f32 *m = &fm[j * 12];
		for (i32 r = 0; r < 3; ++r) {
			op[r] += w * (m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3]);
			on[r] += w * (m[r * 4] * n[0] + m[r * 4 + 1] * n[1] + m[r * 4 + 2] * n[2]);
		}
		sum += w;
	}
	if (sum == 0.0f) {
		// Unweighted vertices stay in the rest pose
		memcpy(op, p, sizeof(f32) * 3);
		memcpy(on, n, sizeof(f32) * 3);
	}
	f32 l = sqrtf(on[0] * on[0] + on[1] * on[1] + on[2] * on[2]);
	if (l > 1e-6f) {
		on[0] /= l;
		on[1] /= l;
		on[2] /= l;
	}
}

static f32 *ops_skin_tmp     = NULL;
static u32  ops_skin_tmp_cap = 0;

static void ops_skin_pack(ops_skin_view_t *v, f32 *fm, i16 *posa, i16 *nora) {
	u32 vc = v->h->vertex_count;
	if (ops_skin_tmp_cap < vc) {
		free(ops_skin_tmp);
		ops_skin_tmp     = malloc(sizeof(f32) * 6 * vc);
		ops_skin_tmp_cap = vc;
	}
	f32 mx = 0.0f;
	for (u32 i = 0; i < vc; ++i) {
		f32 *p = &ops_skin_tmp[i * 6];
		ops_skin_vertex(v, fm, i, p, p + 3);
		mx = fmaxf(mx, fmaxf(fabsf(p[0]), fmaxf(fabsf(p[1]), fabsf(p[2]))));
	}
	// Posed out of the packed range (rig poses are not known ahead), grow it
	if (mx > v->h->scale_pos) {
		v->h->scale_pos = mx * 1.25f;
	}
	f32 inv = 32767.0f / v->h->scale_pos;
	for (u32 i = 0; i < vc; ++i) {
		f32 *p          = &ops_skin_tmp[i * 6];
		f32 *n          = p + 3;
		posa[i * 4]     = (i16)(p[0] * inv);
		posa[i * 4 + 1] = (i16)(p[1] * inv);
		posa[i * 4 + 2] = (i16)(p[2] * inv);
		posa[i * 4 + 3] = (i16)(n[2] * 32767.0f);
		nora[i * 2]     = (i16)(n[0] * 32767.0f);
		nora[i * 2 + 1] = (i16)(n[1] * 32767.0f);
	}
}

bool ops_skin_apply_posed(buffer_t *blob, i32 frame, skin_bone_rot_t *rots, i32 rot_count, i16_array_t *posa, i16_array_t *nora, f32 *scale_pos) {
	ops_skin_view_t v;
	if (!ops_skin_view(blob, &v) || v.h->frame_count == 0 || posa->length != v.h->vertex_count * 4 || nora->length != v.h->vertex_count * 2) {
		return false;
	}
	f32 *fm = ops_skin_eval_mats(&v, frame % v.h->frame_count, rots, rot_count);
	ops_skin_pack(&v, fm, posa->buffer, nora->buffer);
	*scale_pos = v.h->scale_pos;
	return true;
}

bool ops_skin_apply(buffer_t *blob, i32 frame, i16_array_t *posa, i16_array_t *nora, f32 *scale_pos) {
	return ops_skin_apply_posed(blob, frame, NULL, 0, posa, nora, scale_pos);
}

mat4_t ops_skin_bone_mat(buffer_t *blob, i32 frame, i32 bone, skin_bone_rot_t *rots, i32 rot_count) {
	ops_skin_view_t v;
	if (!ops_skin_view(blob, &v) || v.h->frame_count == 0 || bone < 0 || (u32)bone >= v.h->joint_count) {
		return mat4_identity();
	}
	f32   *fm  = ops_skin_eval_mats(&v, frame % v.h->frame_count, rots, rot_count);
	f32   *m   = &fm[bone * 12];
	mat4_t out = mat4_identity();
	out.m00    = m[0];
	out.m10    = m[1];
	out.m20    = m[2];
	out.m30    = m[3];
	out.m01    = m[4];
	out.m11    = m[5];
	out.m21    = m[6];
	out.m31    = m[7];
	out.m02    = m[8];
	out.m12    = m[9];
	out.m22    = m[10];
	out.m32    = m[11];
	return out;
}

// parents, heads and tails can be NULL to leave out the bone section
buffer_t *ops_skin_blob_create(char *name, i32 vc, f32 *pos, f32 *nor, f32 *tex, i32 ic, u32 *ind, u16 *joints, f32 *weights, i32 jc, i32 fc, f32 *mats,
                                i32 *parents, f32 *heads, f32 *tails) {
	u32       name_len = name != NULL ? (u32)strlen(name) : 0;
	u32       size     = ops_skin_size(vc, ic, jc, fc, name_len);
	bool      bones    = parents != NULL && heads != NULL && tails != NULL;
	buffer_t *blob     = buffer_create(size + (bones ? 4 + jc * 7 * 4 : 0));
	memset(blob->buffer, 0, blob->length);
	ops_skin_header_t *h = (ops_skin_header_t *)blob->buffer;
	h->magic              = OPS_SKIN_MAGIC;
	h->version            = OPS_SKIN_VERSION;
	h->vertex_count       = vc;
	h->index_count        = ic;
	h->joint_count        = jc;
	h->frame_count        = fc;
	h->scale_pos          = 1.0f;
	h->name_len           = name_len;
	ops_skin_view_t v;
	ops_skin_view(blob, &v);
	memcpy(v.name, name, name_len);
	memcpy(v.pos, pos, sizeof(f32) * vc * 3);
	memcpy(v.nor, nor, sizeof(f32) * vc * 3);
	memcpy(v.tex, tex, sizeof(f32) * vc * 2);
	memcpy(v.ind, ind, sizeof(u32) * ic);
	memcpy(v.joints, joints, sizeof(u16) * vc * 4);
	memcpy(v.weights, weights, sizeof(f32) * vc * 4);
	memcpy(v.mats, mats, sizeof(f32) * fc * jc * 12);
	if (bones) {
		*(u32 *)(blob->buffer + size) = OPS_SKIN_BONES;
		ops_skin_view(blob, &v);
		memcpy(v.parents, parents, sizeof(i32) * jc);
		memcpy(v.heads, heads, sizeof(f32) * jc * 3);
		memcpy(v.tails, tails, sizeof(f32) * jc * 3);
	}

	f32 scale = 1e-6f;
	for (i32 f = 0; f < fc; ++f) {
		f32 *fm = &v.mats[(size_t)f * jc * 12];
		for (i32 i = 0; i < vc; ++i) {
			f32 p[3], n[3];
			ops_skin_vertex(&v, fm, i, p, n);
			scale = fmaxf(scale, fmaxf(fabsf(p[0]), fmaxf(fabsf(p[1]), fabsf(p[2]))));
		}
	}
	h->scale_pos = scale;
	return blob;
}

static void ops_skin_transform(f32 *m, f32 *p, f32 *out) {
	for (i32 r = 0; r < 3; ++r) {
		out[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
	}
}

// Bones posed at a frame as segments of 7 floats: head xyz, tail xyz, relation line flag
f32 *ops_skin_bones(buffer_t *blob, i32 frame, i32 *count) {
	*count = 0;
	ops_skin_view_t v;
	if (!ops_skin_view(blob, &v) || v.parents == NULL || v.h->frame_count == 0 || v.h->joint_count == 0) {
		return NULL;
	}
	i32  jc  = v.h->joint_count;
	f32 *fm  = &v.mats[(size_t)(frame % v.h->frame_count) * jc * 12];
	f32 *out = malloc(sizeof(f32) * 7 * jc * 2);
	i32  n   = 0;
	for (i32 j = 0; j < jc; ++j) {
		f32 *o = &out[n++ * 7];
		ops_skin_transform(&fm[j * 12], &v.heads[j * 3], &o[0]);
		ops_skin_transform(&fm[j * 12], &v.tails[j * 3], &o[3]);
		o[6]  = 0.0f;
		i32 p = v.parents[j];
		if (p >= 0 && p < jc) {
			f32 *t  = &v.tails[p * 3];
			f32 *h  = &v.heads[j * 3];
			f32  dx = t[0] - h[0], dy = t[1] - h[1], dz = t[2] - h[2];
			if (dx * dx + dy * dy + dz * dz > 1e-8f) {
				o = &out[n++ * 7];
				ops_skin_transform(&fm[p * 12], t, &o[0]);
				ops_skin_transform(&fm[j * 12], h, &o[3]);
				o[6] = 1.0f;
			}
		}
	}
	f32 inv = 1.0f / v.h->scale_pos;
	for (i32 i = 0; i < n; ++i) {
		for (i32 k = 0; k < 6; ++k) {
			out[i * 7 + k] *= inv;
		}
	}
	*count = n;
	return out;
}

raw_mesh_t *ops_skin_raw_mesh(buffer_t *blob) {
	ops_skin_view_t v;
	if (!ops_skin_view(blob, &v)) {
		return NULL;
	}
	i32         vc  = v.h->vertex_count;
	raw_mesh_t *raw = calloc(1, sizeof(raw_mesh_t));
	raw->name       = calloc(1, v.h->name_len + 1);
	memcpy(raw->name, v.name, v.h->name_len);
	raw->posa = i16_array_create(vc * 4);
	raw->nora = i16_array_create(vc * 2);
	raw->texa = i16_array_create(vc * 2);
	raw->inda = u32_array_create(v.h->index_count);
	if (v.h->frame_count > 0) {
		ops_skin_pack(&v, v.mats, raw->posa->buffer, raw->nora->buffer);
	}
	for (i32 i = 0; i < vc * 2; ++i) {
		raw->texa->buffer[i] = (i16)(v.tex[i] * 32767.0f);
	}
	memcpy(raw->inda->buffer, v.ind, sizeof(u32) * v.h->index_count);
	raw->vertex_count = vc;
	raw->index_count  = v.h->index_count;
	raw->scale_pos    = v.h->scale_pos;
	raw->scale_tex    = 1.0f;
	raw->blob         = blob;
	return raw;
}

static void *ops_skin_import(char *path) {
	buffer_t *b    = data_get_blob(path);
	buffer_t *blob = buffer_create(b->length);
	memcpy(blob->buffer, b->buffer, b->length);
	data_delete_blob(path); // Regenerated files are picked up again on the next import
	raw_mesh_t *raw = ops_skin_raw_mesh(blob);
	if (raw == NULL) {
		console_error(strings_failed_to_read_mesh_data());
	}
	return raw;
}

extern string_array_t *_path_mesh_formats;

void ops_skin_init() {
	path_mesh_formats(); // Init array
	any_map_set(import_mesh_importers, "skin", ops_skin_import);
	any_array_push(_path_mesh_formats, "skin");
}
