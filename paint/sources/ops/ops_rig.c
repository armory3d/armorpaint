#include "../global.h"

// The rigs are saved in project->rigs: u32 magic, u32 next id, u32 rig count, then per rig
// u32 id, char name[32], char object[64], u32 bone_count, u32 key_count, rig_bone_data_t[bone_count], rig_key_t[key_count]

#define RIG_MAGIC     0x32474952 // "RIG2", blob section
#define RIGS_MAGIC    0x4f474952 // "RIGO", project data
#define RIG_OBJ_LEN   64
#define RIG_MAX_BONES 64
#define RIG_NAME_LEN  32

typedef struct rig_bone {
	char name[RIG_NAME_LEN];
	i32  parent;
	f32  head[3]; // Rest, world space
	f32  tail[3];
	f32  pose[6]; // Rotation xyz (degrees), location xyz
	f32  world[12];
} rig_bone_t;

typedef struct rig_bone_data {
	char name[RIG_NAME_LEN];
	i32  parent;
	f32  head[3];
	f32  tail[3];
} rig_bone_data_t;

typedef struct rig_key {
	i32 bone;
	i32 frame;
	f32 pose[6];
} rig_key_t;

typedef struct rig {
	u32            id;
	char           name[RIG_NAME_LEN];
	mesh_object_t *obj; // The rig object, bones are in its space
	rig_bone_t     bones[RIG_MAX_BONES];
	i32            nbones;
	rig_key_t     *keys; // Sorted by bone, then frame
	i32            nkeys;
	i32            keys_cap;
	f32            frame_last;
} rig_t;

static rig_t   **rig_list    = NULL;
static i32       rig_nrigs   = 0;
static i32       rig_cap     = 0;
static u32       rig_next_id = 1;
static i32       rig_active_ = -1;
static void     *rig_owned[256]; // Blobs created here, freed when replaced
static i32       rig_nowned        = 0;
static buffer_t *rig_export_buf    = NULL;
i32              rig_selected_bone = -1; // In the active rig

static rig_t *rig_cur() {
	return rig_active_ >= 0 && rig_active_ < rig_nrigs ? rig_list[rig_active_] : NULL;
}

static rig_t *rig_by_id(u32 id) {
	for (i32 i = 0; i < rig_nrigs; ++i) {
		if (rig_list[i]->id == id) {
			return rig_list[i];
		}
	}
	return NULL;
}

static rig_t *rig_new(char *name, u32 id) {
	if (rig_nrigs == rig_cap) {
		rig_cap  = rig_cap == 0 ? 8 : rig_cap * 2;
		rig_list = realloc(rig_list, sizeof(rig_t *) * rig_cap);
	}
	rig_t *r      = calloc(1, sizeof(rig_t));
	r->id         = id;
	r->frame_last = -1.0f;
	char *n       = name != NULL && name[0] != '\0' ? name : string("Rig %d", rig_nrigs + 1);
	strncpy(r->name, n, RIG_NAME_LEN - 1);
	rig_list[rig_nrigs++] = r;
	if (id >= rig_next_id) {
		rig_next_id = id + 1;
	}
	return r;
}

// The rig object while it is in the scene
static mesh_object_t *rig_obj(rig_t *r) {
	return r != NULL && r->obj != NULL && g_project->_->paint_objects != NULL && array_index_of(g_project->_->paint_objects, r->obj) >= 0 ? r->obj : NULL;
}

static void rig_object_matrix(mesh_object_t *o, f32 *out);
static void rig_identity(f32 *m);

// Rig space to world
static void rig_space(rig_t *r, f32 *out) {
	if (rig_obj(r) != NULL) {
		rig_object_matrix(r->obj, out);
	}
	else {
		rig_identity(out);
	}
}

static mesh_object_t *rig_object_create(char *name) {
	mesh_data_t *md = ops_shape_make_data("empty");
	md->name        = string_copy(name);
	return tab_meshes_append_data(md);
}

static void rig_reparent_keep_world(object_t *child, object_t *parent) {
	if (child->parent == parent) {
		return;
	}
	mat4_t world = child->transform->world;
	object_set_parent(child, parent);
	mat4_t parent_world = child->parent != NULL ? child->parent->transform->world : mat4_identity();
	transform_set_matrix(child->transform, mat4_mult_mat(world, mat4_inv(parent_world)));
	tab_meshes_sort_hierarchy();
	g_project->mesh_parents = i32_array_create(0); // Parents are written from the scene on save
}

// 3x4 row-major affine matrices

static void rig_identity(f32 *m) {
	memset(m, 0, sizeof(f32) * 12);
	m[0] = m[5] = m[10] = 1.0f;
}

static void rig_mul(f32 *a, f32 *b, f32 *out) {
	f32 m[12];
	for (i32 r = 0; r < 3; ++r) {
		for (i32 c = 0; c < 4; ++c) {
			m[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + (c == 3 ? a[r * 4 + 3] : 0.0f);
		}
	}
	memcpy(out, m, sizeof(m));
}

static void rig_inverse(f32 *a, f32 *out) {
	f32 c00 = a[5] * a[10] - a[6] * a[9];
	f32 c01 = a[6] * a[8] - a[4] * a[10];
	f32 c02 = a[4] * a[9] - a[5] * a[8];
	f32 det = a[0] * c00 + a[1] * c01 + a[2] * c02;
	f32 id  = fabsf(det) > 1e-12f ? 1.0f / det : 0.0f;
	f32 m[12];
	m[0]  = c00 * id;
	m[1]  = (a[2] * a[9] - a[1] * a[10]) * id;
	m[2]  = (a[1] * a[6] - a[2] * a[5]) * id;
	m[4]  = c01 * id;
	m[5]  = (a[0] * a[10] - a[2] * a[8]) * id;
	m[6]  = (a[2] * a[4] - a[0] * a[6]) * id;
	m[8]  = c02 * id;
	m[9]  = (a[1] * a[8] - a[0] * a[9]) * id;
	m[10] = (a[0] * a[5] - a[1] * a[4]) * id;
	for (i32 r = 0; r < 3; ++r) {
		m[r * 4 + 3] = -(m[r * 4] * a[3] + m[r * 4 + 1] * a[7] + m[r * 4 + 2] * a[11]);
	}
	memcpy(out, m, sizeof(m));
}

static void rig_xform(f32 *m, f32 *p, f32 *out) {
	f32 o[3];
	for (i32 r = 0; r < 3; ++r) {
		o[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
	}
	memcpy(out, o, sizeof(o));
}

static void rig_object_matrix(mesh_object_t *o, f32 *out) {
	mat4_t w = o->base->transform->world;
	for (i32 r = 0; r < 3; ++r) {
		for (i32 c = 0; c < 4; ++c) {
			out[r * 4 + c] = w.m[c * 4 + r];
		}
	}
}

// Basis = translation * Rz * Ry * Rx
static void rig_basis(f32 *pose, f32 *out) {
	f32 d  = 3.14159265f / 180.0f;
	f32 cx = cosf(pose[0] * d), sx = sinf(pose[0] * d);
	f32 cy = cosf(pose[1] * d), sy = sinf(pose[1] * d);
	f32 cz = cosf(pose[2] * d), sz = sinf(pose[2] * d);
	out[0]  = cz * cy;
	out[1]  = cz * sy * sx - sz * cx;
	out[2]  = cz * sy * cx + sz * sx;
	out[3]  = pose[3];
	out[4]  = sz * cy;
	out[5]  = sz * sy * sx + cz * cx;
	out[6]  = sz * sy * cx - cz * sx;
	out[7]  = pose[4];
	out[8]  = -sy;
	out[9]  = cy * sx;
	out[10] = cy * cx;
	out[11] = pose[5];
}

static void rig_update_world(rig_t *r) {
	for (i32 i = 0; i < r->nbones; ++i) {
		rig_bone_t *b = &r->bones[i];
		f32         local[12], basis[12];
		rig_identity(local);
		f32 *ph   = b->parent >= 0 ? r->bones[b->parent].head : NULL;
		local[3]  = b->head[0] - (ph != NULL ? ph[0] : 0.0f);
		local[7]  = b->head[1] - (ph != NULL ? ph[1] : 0.0f);
		local[11] = b->head[2] - (ph != NULL ? ph[2] : 0.0f);
		if (b->parent >= 0) {
			rig_mul(r->bones[b->parent].world, local, local);
		}
		rig_basis(b->pose, basis);
		rig_mul(local, basis, b->world);
	}
}

// Skinning matrix of a bone in world space: world * rest^-1
static void rig_skin_matrix(rig_t *r, i32 i, f32 *out) {
	rig_bone_t *b = &r->bones[i];
	memcpy(out, b->world, sizeof(f32) * 12);
	for (i32 r = 0; r < 3; ++r) {
		out[r * 4 + 3] -= b->world[r * 4] * b->head[0] + b->world[r * 4 + 1] * b->head[1] + b->world[r * 4 + 2] * b->head[2];
	}
}

// Blob layout

typedef struct rig_blob_view {
	ops_skin_header_t *h;
	u32                 size; // Skin part without the bone section
	f32                *pos;
	f32                *nor;
	f32                *tex;
	u32                *ind;
	u16                *joints;
	f32                *weights;
	f32                *mats;
	u32                *rig; // Magic and rig id, NULL when not bound to a rig
} rig_blob_view_t;

static bool rig_blob_view(buffer_t *blob, rig_blob_view_t *v) {
	ops_skin_view_t s;
	if (!ops_skin_view(blob, &s) || s.parents == NULL) {
		return false;
	}
	ops_skin_header_t *h = s.h;
	v->h                  = h;
	v->size               = ops_skin_size(h->vertex_count, h->index_count, h->joint_count, h->frame_count, h->name_len);
	v->pos                = s.pos;
	v->nor                = s.nor;
	v->tex                = s.tex;
	v->ind                = s.ind;
	v->joints             = s.joints;
	v->weights            = s.weights;
	v->mats               = s.mats;
	u32 off               = v->size + 4 + h->joint_count * 7 * 4;
	v->rig                = (blob->length >= off + 8 && *(u32 *)(blob->buffer + off) == RIG_MAGIC) ? (u32 *)(blob->buffer + off) : NULL;
	return v->rig != NULL;
}

static bool rig_is_bound(mesh_object_t *o) {
	rig_blob_view_t v;
	return o->data->_->skin_blob != NULL && rig_blob_view(o->data->_->skin_blob, &v);
}

// The rig a mesh is bound to, NULL when unbound
static rig_t *rig_of(mesh_object_t *o) {
	rig_blob_view_t v;
	return o->data->_->skin_blob != NULL && rig_blob_view(o->data->_->skin_blob, &v) ? rig_by_id(v.rig[1]) : NULL;
}

bool rig_mesh_bound(mesh_object_t *o) {
	return rig_is_bound(o);
}

static void rig_blob_replace(mesh_data_t *md, buffer_t *blob) {
	buffer_t *old = md->_->skin_blob;
	for (i32 i = 0; old != NULL && i < g_project->_->paint_objects->length; ++i) {
		mesh_data_t *other = g_project->_->paint_objects->buffer[i]->data;
		if (other != md && other->_->skin_blob == old) {
			old = NULL; // Shared by a duplicate
		}
	}
	for (i32 i = 0; old != NULL && i < rig_nowned; ++i) {
		if (rig_owned[i] == old) {
			free(old->buffer);
			free(old);
			rig_owned[i] = rig_owned[--rig_nowned];
			break;
		}
	}
	md->_->skin_blob  = blob;
	md->_->skin_frame = -1;
	if (blob != NULL && rig_nowned < 256) {
		rig_owned[rig_nowned++] = blob;
	}
}

// Writes a blob bound to a rig from rest data, with the current bones
static buffer_t *rig_blob_create(rig_t *r, mesh_object_t *o, i32 vc, f32 *pos, f32 *nor, f32 *tex, i32 ic, u32 *ind, u16 *joints, f32 *weights) {
	i32  jc = r->nbones > 0 ? r->nbones : 1;
	f32  w[12], winv[12], rs[12];
	f32 *mats    = malloc(sizeof(f32) * 12 * jc);
	i32 *parents = malloc(sizeof(i32) * jc);
	f32 *heads   = calloc(3 * jc, sizeof(f32));
	f32 *tails   = calloc(3 * jc, sizeof(f32));
	rig_object_matrix(o, w);
	rig_inverse(w, winv);
	rig_space(r, rs);
	rig_mul(winv, rs, winv); // Rig space to mesh space
	for (i32 j = 0; j < jc; ++j) {
		rig_identity(&mats[j * 12]);
		parents[j] = j < r->nbones ? r->bones[j].parent : -1;
		if (j < r->nbones) {
			rig_xform(winv, r->bones[j].head, &heads[j * 3]);
			rig_xform(winv, r->bones[j].tail, &tails[j * 3]);
		}
	}
	buffer_t *skin = ops_skin_blob_create(o->base->name, vc, pos, nor, tex, ic, ind, joints, weights, jc, 1, mats, parents, heads, tails);
	buffer_t *blob = buffer_create(skin->length + 8);
	memcpy(blob->buffer, skin->buffer, skin->length);
	u32 *s = (u32 *)(blob->buffer + skin->length);
	s[0]   = RIG_MAGIC;
	s[1]   = r->id;
	free(skin->buffer);
	free(skin);
	free(mats);
	free(parents);
	free(heads);
	free(tails);
	return blob;
}

// Rewrites a bound blob for the current bones and keys, the weights of a removed bone go to bone "to"
static void rig_blob_rebuild(rig_t *r, mesh_object_t *o, i32 removed, i32 to) {
	rig_blob_view_t v;
	if (!rig_blob_view(o->data->_->skin_blob, &v)) {
		return;
	}
	i32 vc = v.h->vertex_count;
	if (removed >= 0) {
		for (i32 i = 0; i < vc * 4; ++i) {
			i32 j = v.joints[i];
			if (j == removed) {
				j = to;
			}
			else if (j > removed) {
				j--;
			}
			v.joints[i] = (u16)j;
		}
	}
	buffer_t *blob = rig_blob_create(r, o, vc, v.pos, v.nor, v.tex, v.h->index_count, v.ind, v.joints, v.weights);
	rig_blob_replace(o->data, blob);
}

static void rig_rebuild_all(rig_t *r, i32 removed, i32 to) {
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if (rig_of(o) == r) {
			rig_blob_rebuild(r, o, removed, to);
		}
	}
}

// Poses the meshes bound to a rig with its current bone pose, returns whether any was posed
static bool rig_apply_rig(rig_t *r) {
	rig_update_world(r);
	if (g_project->_->paint_objects == NULL) {
		return false;
	}
	bool any = false;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if (rig_of(o) != r) {
			continue;
		}
		rig_blob_view_t v;
		rig_blob_view(o->data->_->skin_blob, &v);
		if ((i32)v.h->joint_count != (r->nbones > 0 ? r->nbones : 1)) {
			rig_blob_rebuild(r, o, -1, 0);
			rig_blob_view(o->data->_->skin_blob, &v);
		}
		// Mesh space to rig space and back
		f32 w[12], winv[12], rs[12], rsinv[12];
		rig_object_matrix(o, w);
		rig_space(r, rs);
		rig_inverse(rs, rsinv);
		rig_mul(rsinv, w, w);
		rig_inverse(w, winv);
		for (i32 j = 0; j < r->nbones; ++j) {
			f32 m[12];
			rig_skin_matrix(r, j, m);
			rig_mul(winv, m, m);
			rig_mul(m, w, &v.mats[j * 12]);
		}
		o->data->_->skin_frame = -1;
		if (project_reskin_object(o, 0)) {
			any = true;
		}
	}
	return any;
}

static void rig_apply_one(rig_t *r) {
	if (r != NULL && rig_apply_rig(r)) {
		project_reskin_finish();
	}
}

// Poses the meshes bound to the active rig
void rig_apply() {
	rig_apply_one(rig_cur());
}

// Keys

static i32 rig_key_index(rig_t *r, i32 bone, i32 frame) {
	for (i32 i = 0; r != NULL && i < r->nkeys; ++i) {
		if (r->keys[i].bone == bone && r->keys[i].frame == frame) {
			return i;
		}
	}
	return -1;
}

static void rig_key_set_in(rig_t *r, i32 bone, i32 frame, f32 *pose) {
	if (r == NULL || bone < 0 || bone >= r->nbones || frame < 0) {
		return;
	}
	i32 i = rig_key_index(r, bone, frame);
	if (i >= 0) {
		memcpy(r->keys[i].pose, pose, sizeof(f32) * 6);
		return;
	}
	if (r->nkeys == r->keys_cap) {
		r->keys_cap = r->keys_cap == 0 ? 64 : r->keys_cap * 2;
		r->keys     = realloc(r->keys, sizeof(rig_key_t) * r->keys_cap);
	}
	i = 0;
	while (i < r->nkeys && (r->keys[i].bone < bone || (r->keys[i].bone == bone && r->keys[i].frame < frame))) {
		i++;
	}
	memmove(&r->keys[i + 1], &r->keys[i], sizeof(rig_key_t) * (r->nkeys - i));
	r->keys[i].bone  = bone;
	r->keys[i].frame = frame;
	memcpy(r->keys[i].pose, pose, sizeof(f32) * 6);
	r->nkeys++;
}

void rig_key_set(i32 bone, i32 frame, f32 rx, f32 ry, f32 rz, f32 lx, f32 ly, f32 lz) {
	f32 pose[6] = {rx, ry, rz, lx, ly, lz};
	rig_key_set_in(rig_cur(), bone, frame, pose);
}

// Keys the current pose of a bone
void rig_key(i32 bone, i32 frame) {
	rig_t *r = rig_cur();
	if (r != NULL && bone >= 0 && bone < r->nbones) {
		rig_key_set_in(r, bone, frame, r->bones[bone].pose);
	}
}

static void rig_key_remove_in(rig_t *r, i32 bone, i32 frame) {
	i32 i = rig_key_index(r, bone, frame);
	if (i >= 0) {
		memmove(&r->keys[i], &r->keys[i + 1], sizeof(rig_key_t) * (r->nkeys - i - 1));
		r->nkeys--;
	}
}

void rig_key_remove(i32 bone, i32 frame) {
	rig_key_remove_in(rig_cur(), bone, frame);
}

// Removes all keys of the active rig, the pose stays
void rig_key_clear() {
	if (rig_cur() != NULL) {
		rig_cur()->nkeys = 0;
	}
}

bool rig_key_exists(i32 bone, i32 frame) {
	return rig_key_index(rig_cur(), bone, frame) >= 0;
}

// Keys of a bone, or of all bones with -1
i32 rig_key_count(i32 bone) {
	rig_t *r = rig_cur();
	i32    n = 0;
	for (i32 i = 0; r != NULL && i < r->nkeys; ++i) {
		if (bone < 0 || r->keys[i].bone == bone) {
			n++;
		}
	}
	return n;
}

// Frame of the i-th key of a bone, -1 when out of range
i32 rig_key_frame(i32 bone, i32 index) {
	rig_t *r = rig_cur();
	for (i32 i = 0; r != NULL && i < r->nkeys; ++i) {
		if (r->keys[i].bone == bone && index-- == 0) {
			return r->keys[i].frame;
		}
	}
	return -1;
}

static f32 rig_catmull(f32 p0, f32 p1, f32 p2, f32 p3, f32 t) {
	f32 t2 = t * t;
	f32 t3 = t2 * t;
	return 0.5f * (2.0f * p1 + (p2 - p0) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 + (3.0f * p1 - p0 - 3.0f * p2 + p3) * t3);
}

// Poses the keyed bones of a rig at a frame, smoothly through the keys; bones without keys keep their pose
static void rig_evaluate_rig(rig_t *r, f32 frame) {
	r->frame_last = frame;
	i32 i         = 0;
	while (i < r->nkeys) {
		i32 bone = r->keys[i].bone;
		i32 n    = 0;
		while (i + n < r->nkeys && r->keys[i + n].bone == bone) {
			n++;
		}
		if (bone < 0 || bone >= r->nbones) {
			i += n;
			continue;
		}
		rig_key_t *k = &r->keys[i];
		f32       *p = r->bones[bone].pose;
		if (frame <= k[0].frame) {
			memcpy(p, k[0].pose, sizeof(f32) * 6);
		}
		else if (frame >= k[n - 1].frame) {
			memcpy(p, k[n - 1].pose, sizeof(f32) * 6);
		}
		else {
			i32 s = 0;
			while (k[s + 1].frame <= frame) {
				s++;
			}
			f32        t  = (frame - k[s].frame) / (f32)(k[s + 1].frame - k[s].frame);
			rig_key_t *k0 = &k[s > 0 ? s - 1 : s];
			rig_key_t *k3 = &k[s + 2 < n ? s + 2 : s + 1];
			for (i32 c = 0; c < 6; ++c) {
				p[c] = rig_catmull(k0->pose[c], k[s].pose[c], k[s + 1].pose[c], k3->pose[c], t);
			}
		}
		i += n;
	}
}

// Poses all rigs at a frame now
void rig_evaluate(f32 frame) {
	bool any = false;
	for (i32 i = 0; i < rig_nrigs; ++i) {
		rig_evaluate_rig(rig_list[i], frame);
		any = rig_apply_rig(rig_list[i]) || any;
	}
	if (any) {
		project_reskin_finish();
	}
}

// Called by the timeline, poses only when the frame changes so that unkeyed edits stay until then
void rig_set_frame(f32 frame) {
	bool any = false;
	for (i32 i = 0; i < rig_nrigs; ++i) {
		rig_t *r = rig_list[i];
		if (r->nbones > 0 && frame != r->frame_last) {
			rig_evaluate_rig(r, frame);
			any = rig_apply_rig(r) || any;
		}
	}
	if (any) {
		project_reskin_finish();
	}
}

// Rigs

// Creates a rig and makes it active, returns its index
i32 rig_create(char *name) {
	rig_t *r          = rig_new(name, rig_next_id);
	r->obj            = rig_object_create(r->name);
	rig_active_       = rig_nrigs - 1;
	rig_selected_bone = -1;
	return rig_active_;
}

i32 rig_count() {
	return rig_nrigs;
}

void rig_set_active(i32 rig) {
	if (rig >= 0 && rig < rig_nrigs && rig != rig_active_) {
		rig_active_       = rig;
		rig_selected_bone = -1;
	}
}

i32 rig_get_active() {
	return rig_cur() != NULL ? rig_active_ : -1;
}

char *rig_name(i32 rig) {
	return rig >= 0 && rig < rig_nrigs ? rig_list[rig]->name : "";
}

void rig_rename(i32 rig, char *name) {
	if (rig >= 0 && rig < rig_nrigs && name != NULL && name[0] != '\0') {
		strncpy(rig_list[rig]->name, name, RIG_NAME_LEN - 1);
	}
}

i32 rig_find(char *name) {
	for (i32 i = 0; i < rig_nrigs; ++i) {
		if (strcmp(rig_list[i]->name, name) == 0) {
			return i;
		}
	}
	return -1;
}

// Bones in a rig and keys of a bone in a rig, for listing all rigs without switching the active one
i32 rig_at_bone_count(i32 rig) {
	return rig >= 0 && rig < rig_nrigs ? rig_list[rig]->nbones : 0;
}

char *rig_at_bone_name(i32 rig, i32 bone) {
	return bone >= 0 && bone < rig_at_bone_count(rig) ? rig_list[rig]->bones[bone].name : "";
}

i32 rig_at_bone_parent(i32 rig, i32 bone) {
	return bone >= 0 && bone < rig_at_bone_count(rig) ? rig_list[rig]->bones[bone].parent : -1;
}

bool rig_at_key_exists(i32 rig, i32 bone, i32 frame) {
	if (rig < 0 || rig >= rig_nrigs) {
		return false;
	}
	if (bone >= 0) {
		return rig_key_index(rig_list[rig], bone, frame) >= 0;
	}
	for (i32 i = 0; i < rig_list[rig]->nkeys; ++i) {
		if (rig_list[rig]->keys[i].frame == frame) {
			return true;
		}
	}
	return false;
}

// Keys every bone of the active rig at a frame
void rig_key_all(i32 frame) {
	rig_t *r = rig_cur();
	for (i32 j = 0; r != NULL && j < r->nbones; ++j) {
		rig_key_set_in(r, j, frame, r->bones[j].pose);
	}
}

// Removes the keys of every bone of the active rig at a frame
void rig_key_remove_all(i32 frame) {
	rig_t *r = rig_cur();
	for (i32 j = 0; r != NULL && j < r->nbones; ++j) {
		rig_key_remove_in(r, j, frame);
	}
}

// Removes the keys of all rigs
void rig_key_clear_all() {
	for (i32 i = 0; i < rig_nrigs; ++i) {
		rig_list[i]->nkeys = 0;
	}
}

// Bones (of the active rig)

i32 rig_bone_count() {
	return rig_cur() != NULL ? rig_cur()->nbones : 0;
}

static rig_bone_t *rig_bone(i32 bone) {
	rig_t *r = rig_cur();
	return r != NULL && bone >= 0 && bone < r->nbones ? &r->bones[bone] : NULL;
}

static void rig_bone_name_set(rig_bone_t *b, i32 bone, char *name) {
	char *n = name != NULL && name[0] != '\0' ? name : string("Bone %d", bone);
	strncpy(b->name, n, RIG_NAME_LEN - 1);
	b->name[RIG_NAME_LEN - 1] = '\0';
}

// Adds a bone from head to tail in the rig object's space (world space while it is at the origin) to the active rig, created
// when there is none; parent is a bone index or -1, returns the bone index
i32 rig_bone_add(char *name, i32 parent, f32 hx, f32 hy, f32 hz, f32 tx, f32 ty, f32 tz) {
	if (rig_cur() == NULL) {
		rig_create("");
	}
	rig_t *r = rig_cur();
	if (r->nbones == RIG_MAX_BONES) {
		return -1;
	}
	i32         i = r->nbones++;
	rig_bone_t *b = &r->bones[i];
	memset(b, 0, sizeof(rig_bone_t));
	rig_bone_name_set(b, i, name);
	b->parent  = parent >= 0 && parent < i ? parent : -1;
	b->head[0] = hx;
	b->head[1] = hy;
	b->head[2] = hz;
	b->tail[0] = tx;
	b->tail[1] = ty;
	b->tail[2] = tz;
	rig_apply();
	return i;
}

void rig_bone_set_rest(i32 bone, f32 hx, f32 hy, f32 hz, f32 tx, f32 ty, f32 tz) {
	rig_bone_t *b = rig_bone(bone);
	if (b == NULL) {
		return;
	}
	b->head[0] = hx;
	b->head[1] = hy;
	b->head[2] = hz;
	b->tail[0] = tx;
	b->tail[1] = ty;
	b->tail[2] = tz;
	rig_apply();
}

void rig_bone_rename(i32 bone, char *name) {
	rig_bone_t *b = rig_bone(bone);
	if (b != NULL) {
		rig_bone_name_set(b, bone, name);
	}
}

// Removes a bone, its children and weights move to its parent (or the first bone)
void rig_bone_remove(i32 bone) {
	rig_t *r = rig_cur();
	if (rig_bone(bone) == NULL) {
		return;
	}
	i32 parent = r->bones[bone].parent;
	for (i32 i = bone + 1; i < r->nbones; ++i) {
		r->bones[i - 1] = r->bones[i];
	}
	r->nbones--;
	for (i32 i = 0; i < r->nbones; ++i) {
		i32 p              = r->bones[i].parent;
		r->bones[i].parent = p == bone ? parent : p > bone ? p - 1 : p;
	}
	i32 n = 0;
	for (i32 i = 0; i < r->nkeys; ++i) {
		if (r->keys[i].bone == bone) {
			continue;
		}
		r->keys[n] = r->keys[i];
		if (r->keys[n].bone > bone) {
			r->keys[n].bone--;
		}
		n++;
	}
	r->nkeys = n;
	if (rig_selected_bone >= r->nbones) {
		rig_selected_bone = r->nbones - 1;
	}
	rig_rebuild_all(r, bone, parent >= 0 ? parent : 0);
	rig_apply();
}

i32 rig_bone_find(char *name) {
	rig_t *r = rig_cur();
	for (i32 i = 0; r != NULL && i < r->nbones; ++i) {
		if (strcmp(r->bones[i].name, name) == 0) {
			return i;
		}
	}
	return -1;
}

char *rig_bone_name(i32 bone) {
	return rig_bone(bone) != NULL ? rig_bone(bone)->name : "";
}

i32 rig_bone_parent(i32 bone) {
	return rig_bone(bone) != NULL ? rig_bone(bone)->parent : -1;
}

// Channel 0-2 pose rotation, 3-5 pose location, 6-8 rest head, 9-11 rest tail (rig space), 12-14 posed head, 15-17 posed tail
// (world)
f32 rig_bone_get(i32 bone, i32 channel) {
	rig_bone_t *b = rig_bone(bone);
	if (b == NULL || channel < 0 || channel > 17) {
		return 0.0f;
	}
	if (channel < 6) {
		return b->pose[channel];
	}
	if (channel < 12) {
		return channel < 9 ? b->head[channel - 6] : b->tail[channel - 9];
	}
	f32 m[12], rs[12], p[3];
	rig_update_world(rig_cur());
	rig_skin_matrix(rig_cur(), bone, m);
	rig_space(rig_cur(), rs);
	rig_mul(rs, m, m);
	rig_xform(m, channel < 15 ? b->head : b->tail, p);
	return p[(channel - 12) % 3];
}

// Sets the current pose of a bone, keep it with rig_key()
void rig_pose(i32 bone, f32 rx, f32 ry, f32 rz, f32 lx, f32 ly, f32 lz) {
	rig_bone_t *b = rig_bone(bone);
	if (b == NULL) {
		return;
	}
	f32 *p = b->pose;
	p[0]   = rx;
	p[1]   = ry;
	p[2]   = rz;
	p[3]   = lx;
	p[4]   = ly;
	p[5]   = lz;
	rig_apply();
}

void rig_select(i32 bone) {
	rig_selected_bone = rig_bone(bone) != NULL ? bone : -1;
}

i32 rig_selected() {
	return rig_selected_bone;
}

// Binding

static bool rig_mesh_rest(mesh_object_t *o, i32 *vc, f32 **pos, f32 **nor, f32 **tex, i32 *ic, u32 **ind) {
	mesh_data_t     *md = o->data;
	ops_skin_view_t sv;
	if (md->_->skin_blob != NULL && ops_skin_view(md->_->skin_blob, &sv)) {
		// Already skinned, take the rest mesh
		*vc  = sv.h->vertex_count;
		*ic  = sv.h->index_count;
		*pos = malloc(sizeof(f32) * 3 * *vc);
		*nor = malloc(sizeof(f32) * 3 * *vc);
		*tex = malloc(sizeof(f32) * 2 * *vc);
		*ind = malloc(sizeof(u32) * *ic);
		memcpy(*pos, sv.pos, sizeof(f32) * 3 * *vc);
		memcpy(*nor, sv.nor, sizeof(f32) * 3 * *vc);
		memcpy(*tex, sv.tex, sizeof(f32) * 2 * *vc);
		memcpy(*ind, sv.ind, sizeof(u32) * *ic);
		return true;
	}
	vertex_array_t *pa = mesh_data_get_vertex_array(md, "pos");
	vertex_array_t *na = mesh_data_get_vertex_array(md, "nor");
	vertex_array_t *ta = mesh_data_get_vertex_array(md, "tex");
	if (pa == NULL || na == NULL || md->index_array == NULL) {
		return false;
	}
	*vc    = pa->values->length / 4;
	*ic    = md->index_array->length;
	*pos   = malloc(sizeof(f32) * 3 * *vc);
	*nor   = malloc(sizeof(f32) * 3 * *vc);
	*tex   = calloc(2 * *vc, sizeof(f32));
	*ind   = malloc(sizeof(u32) * *ic);
	f32 sp = md->scale_pos / 32767.0f;
	f32 st = (md->scale_tex != 0.0f ? md->scale_tex : 1.0f) / 32767.0f;
	for (i32 i = 0; i < *vc; ++i) {
		i16 *p            = &pa->values->buffer[i * 4];
		i16 *n            = &na->values->buffer[i * 2];
		(*pos)[i * 3]     = p[0] * sp;
		(*pos)[i * 3 + 1] = p[1] * sp;
		(*pos)[i * 3 + 2] = p[2] * sp;
		(*nor)[i * 3]     = n[0] / 32767.0f;
		(*nor)[i * 3 + 1] = n[1] / 32767.0f;
		(*nor)[i * 3 + 2] = p[3] / 32767.0f;
		if (ta != NULL) {
			(*tex)[i * 2]     = ta->values->buffer[i * 2] * st;
			(*tex)[i * 2 + 1] = ta->values->buffer[i * 2 + 1] * st;
		}
	}
	memcpy(*ind, md->index_array->buffer, sizeof(u32) * *ic);
	return true;
}

static f32 rig_segment_dist(f32 *p, f32 *a, f32 *b) {
	f32 ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
	f32 ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
	f32 dd    = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
	f32 t     = dd > 0.0f ? (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / dd : 0.0f;
	t         = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
	f32 d[3]  = {ap[0] - ab[0] * t, ap[1] - ab[1] * t, ap[2] - ab[2] * t};
	return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

static void rig_bind_weights(mesh_object_t *o, i32 bone, f32 blend) {
	rig_t *r = rig_cur();
	if (r == NULL || r->nbones == 0 || o == NULL) {
		return;
	}
	for (i32 i = 0; i < rig_nrigs; ++i) {
		if (rig_obj(rig_list[i]) == o) {
			return; // A rig object
		}
	}
	if (nodes_mesh_has_nodes(o)) {
		// Rebuilt by its mesh nodes, it follows the bound meshes it is made from
		console_info(string("%s is built by mesh nodes, bind the meshes it is made from", o->base->name));
		return;
	}
	i32  vc, ic;
	f32 *pos, *nor, *tex;
	u32 *ind;
	if (!rig_mesh_rest(o, &vc, &pos, &nor, &tex, &ic, &ind)) {
		return;
	}
	u16 *joints  = calloc(vc * 4, sizeof(u16));
	f32 *weights = calloc(vc * 4, sizeof(f32));
	if (rig_obj(r) != NULL) {
		// Moves along with the rig object
		rig_reparent_keep_world(o->base, r->obj->base);
	}
	f32 w[12], rs[12];
	rig_object_matrix(o, w);
	rig_space(r, rs);
	f32 *heads = malloc(sizeof(f32) * 3 * r->nbones);
	f32 *tails = malloc(sizeof(f32) * 3 * r->nbones);
	for (i32 j = 0; j < r->nbones; ++j) {
		rig_xform(rs, r->bones[j].head, &heads[j * 3]);
		rig_xform(rs, r->bones[j].tail, &tails[j * 3]);
	}
	if (blend <= 0.0f) {
		// A tenth of the average bone length
		for (i32 j = 0; j < r->nbones; ++j) {
			f32 *h = &heads[j * 3];
			f32 *t = &tails[j * 3];
			blend += sqrtf((t[0] - h[0]) * (t[0] - h[0]) + (t[1] - h[1]) * (t[1] - h[1]) + (t[2] - h[2]) * (t[2] - h[2]));
		}
		blend = fmaxf(blend / r->nbones * 0.1f, 1e-4f);
	}
	f32 *dist = malloc(sizeof(f32) * r->nbones);
	for (i32 v = 0; v < vc; ++v) {
		if (bone >= 0) {
			joints[v * 4]  = (u16)bone;
			weights[v * 4] = 1.0f;
			continue;
		}
		// The closest bone wins, bones up to about "blend" farther blend in: a smooth field, so that separate meshes bound
		// to the rig deform alike where they meet
		f32 p[3];
		rig_xform(w, &pos[v * 3], p);
		f32 best[4] = {0};
		i32 bj[4]   = {0};
		f32 dmin    = 1e30f;
		for (i32 j = 0; j < r->nbones; ++j) {
			dist[j] = rig_segment_dist(p, &heads[j * 3], &tails[j * 3]);
			dmin    = fminf(dmin, dist[j]);
		}
		for (i32 j = 0; j < r->nbones; ++j) {
			f32 wj = expf(-(dist[j] - dmin) / blend);
			for (i32 k = 0; k < 4; ++k) {
				if (wj > best[k]) {
					for (i32 m = 3; m > k; --m) {
						best[m] = best[m - 1];
						bj[m]   = bj[m - 1];
					}
					best[k] = wj;
					bj[k]   = j;
					break;
				}
			}
		}
		f32 sum = best[0] + best[1] + best[2] + best[3];
		for (i32 k = 0; k < 4; ++k) {
			joints[v * 4 + k]  = (u16)bj[k];
			weights[v * 4 + k] = sum > 0.0f ? best[k] / sum : (k == 0 ? 1.0f : 0.0f);
		}
	}
	free(dist);
	free(heads);
	free(tails);
	buffer_t *blob = rig_blob_create(r, o, vc, pos, nor, tex, ic, ind, joints, weights);
	rig_blob_replace(o->data, blob);
	free(pos);
	free(nor);
	free(tex);
	free(ind);
	free(joints);
	free(weights);
	rig_apply();
}

static mesh_object_t *rig_mesh(object_t *o) {
	return o != NULL && o->ext_type != NULL && string_equals(o->ext_type, "mesh_object_t") ? o->ext : NULL;
}

// Binds a mesh to the active rig with automatic weights, blend is the width of the blend between bones in world units
// (0 = a tenth of the average bone length). Bind all touching meshes this way so that they deform alike.
void rig_bind(object_t *o, f32 blend) {
	rig_bind_weights(rig_mesh(o), -1, blend);
}

// Binds a whole mesh rigidly to one bone of the active rig
void rig_bind_bone(object_t *o, i32 bone) {
	if (rig_bone(bone) != NULL) {
		rig_bind_weights(rig_mesh(o), bone, 0.0f);
	}
}

static bool rig_unbind_mesh(mesh_object_t *mo) {
	if (mo == NULL || !rig_is_bound(mo)) {
		return false;
	}
	// Back to the rest pose, then drop the skin
	rig_blob_view_t v;
	rig_blob_view(mo->data->_->skin_blob, &v);
	for (u32 j = 0; j < v.h->joint_count; ++j) {
		rig_identity(&v.mats[j * 12]);
	}
	mo->data->_->skin_frame = -1;
	bool posed              = project_reskin_object(mo, 0);
	rig_blob_replace(mo->data, NULL);
	return posed;
}

void rig_unbind(object_t *o) {
	if (rig_unbind_mesh(rig_mesh(o))) {
		project_reskin_finish();
	}
}

bool rig_is_bound_object(object_t *o) {
	mesh_object_t *mo = rig_mesh(o);
	return mo != NULL && rig_is_bound(mo);
}

// Index of the rig of a rig object
i32 rig_index_of_object(mesh_object_t *mo) {
	for (i32 i = 0; mo != NULL && i < rig_nrigs; ++i) {
		if (rig_obj(rig_list[i]) == mo) {
			return i;
		}
	}
	return -1;
}

// Index of the rig a mesh is bound to, or of the rig of a rig object, -1 otherwise
i32 rig_of_object(object_t *o) {
	mesh_object_t *mo = rig_mesh(o);
	if (rig_index_of_object(mo) >= 0) {
		return rig_index_of_object(mo);
	}
	rig_t *r = mo != NULL ? rig_of(mo) : NULL;
	for (i32 i = 0; r != NULL && i < rig_nrigs; ++i) {
		if (rig_list[i] == r) {
			return i;
		}
	}
	return -1;
}

// The rig object of a rig
object_t *rig_object(i32 rig) {
	return rig >= 0 && rig < rig_nrigs && rig_obj(rig_list[rig]) != NULL ? rig_list[rig]->obj->base : NULL;
}

// World position to the active rig's space
void rig_to_local(f32 *p) {
	f32 rs[12], inv[12];
	rig_space(rig_cur(), rs);
	rig_inverse(rs, inv);
	rig_xform(inv, p, p);
}

// Copies a rig with its rig object, bones, keys and bound meshes, which are bound to the copy; returns its index
i32 rig_duplicate(i32 rig) {
	if (rig < 0 || rig >= rig_nrigs) {
		return -1;
	}
	rig_t *src = rig_list[rig];
	rig_t *r   = rig_new(src->name, rig_next_id);
	memcpy(r->bones, src->bones, sizeof(r->bones));
	r->nbones   = src->nbones;
	r->nkeys    = src->nkeys;
	r->keys_cap = src->nkeys > 64 ? src->nkeys : 64;
	r->keys     = malloc(sizeof(rig_key_t) * r->keys_cap);
	memcpy(r->keys, src->keys, sizeof(rig_key_t) * src->nkeys);
	r->obj = rig_obj(src) != NULL ? ops_mesh_duplicate_object(src->obj) : rig_object_create(r->name);
	strncpy(r->name, r->obj->base->name, RIG_NAME_LEN - 1); // Unique like the object

	// The bound meshes, listed first as duplicates are inserted into the list
	any_array_t *bound = any_array_create(0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		if (rig_of(g_project->_->paint_objects->buffer[i]) == src) {
			any_array_push(bound, g_project->_->paint_objects->buffer[i]);
		}
	}
	for (i32 i = 0; i < bound->length; ++i) {
		mesh_object_t *d = ops_mesh_duplicate_object(bound->buffer[i]);
		if (d == NULL) {
			continue;
		}
		// Own copy of the skin, bound to the new rig
		buffer_t *old  = d->data->_->skin_blob;
		buffer_t *blob = buffer_create(old->length);
		memcpy(blob->buffer, old->buffer, old->length);
		rig_blob_view_t v;
		rig_blob_view(blob, &v);
		v.rig[1] = r->id;
		rig_blob_replace(d->data, blob);
		rig_reparent_keep_world(d->base, r->obj->base);
	}
	array_free(bound);
	free(bound);

	rig_active_       = rig_nrigs - 1;
	rig_selected_bone = -1;
	rig_evaluate_rig(r, (f32)tab_timeline_selected_frame);
	rig_apply_one(r);
	g_context->paint_object = r->obj;
	return rig_active_;
}

static void rig_free(rig_t *r) {
	free(r->keys);
	free(r);
}

// Removes a rig and unbinds its meshes
void rig_remove(i32 rig) {
	if (rig < 0 || rig >= rig_nrigs) {
		return;
	}
	rig_t *r   = rig_list[rig];
	bool   any = false;
	for (i32 i = 0; g_project->_->paint_objects != NULL && i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if (rig_of(o) == r) {
			any = rig_unbind_mesh(o) || any;
		}
	}
	if (any) {
		project_reskin_finish();
	}
	if (rig_obj(r) != NULL) {
		// Its children move up a level, in place
		object_t *o = r->obj->base;
		while (o->children != NULL && o->children->length > 0) {
			rig_reparent_keep_world(o->children->buffer[0], o->parent);
		}
		script_object_remove(o);
	}
	memmove(&rig_list[rig], &rig_list[rig + 1], sizeof(rig_t *) * (rig_nrigs - rig - 1));
	rig_nrigs--;
	rig_free(r);
	if (rig_active_ == rig) {
		rig_active_       = rig_nrigs > 0 ? 0 : -1;
		rig_selected_bone = -1;
	}
	else if (rig_active_ > rig) {
		rig_active_--;
	}
}

// Removes all rigs and unbinds their meshes
void rig_clear() {
	while (rig_nrigs > 0) {
		rig_remove(rig_nrigs - 1);
	}
}

// Project io

void rig_reset() {
	for (i32 i = 0; i < rig_nrigs; ++i) {
		rig_free(rig_list[i]);
	}
	rig_nrigs         = 0;
	rig_next_id       = 1;
	rig_active_       = -1;
	rig_selected_bone = -1;
	rig_nowned        = 0; // Blobs of the old project belong to it now
}

// Reads the rigs from project->rigs
void rig_load() {
	rig_reset();
	buffer_t *b = g_project->rigs;
	if (b == NULL || b->length < 12 || ((u32 *)b->buffer)[0] != RIGS_MAGIC) {
		return;
	}
	u8 *p   = b->buffer;
	u8 *end = b->buffer + b->length;
	u32 n   = ((u32 *)p)[2];
	p += 12;
	for (u32 i = 0; i < n && p + 4 + RIG_NAME_LEN + RIG_OBJ_LEN + 8 <= end; ++i) {
		u32 id = *(u32 *)p;
		p += 4;
		char name[RIG_NAME_LEN];
		memcpy(name, p, RIG_NAME_LEN);
		name[RIG_NAME_LEN - 1] = '\0';
		p += RIG_NAME_LEN;
		char obj[RIG_OBJ_LEN];
		memcpy(obj, p, RIG_OBJ_LEN);
		obj[RIG_OBJ_LEN - 1] = '\0';
		p += RIG_OBJ_LEN;
		u32 nb = ((u32 *)p)[0];
		u32 nk = ((u32 *)p)[1];
		p += 8;
		if (nb > RIG_MAX_BONES || p + nb * sizeof(rig_bone_data_t) + nk * sizeof(rig_key_t) > end) {
			break;
		}
		rig_t           *r  = rig_new(name, id);
		rig_bone_data_t *bd = (rig_bone_data_t *)p;
		for (i32 k = 0; k < g_project->_->paint_objects->length; ++k) {
			if (string_equals(g_project->_->paint_objects->buffer[k]->base->name, obj)) {
				r->obj = g_project->_->paint_objects->buffer[k];
			}
		}
		for (u32 j = 0; j < nb; ++j) {
			memcpy(r->bones[j].name, bd[j].name, RIG_NAME_LEN);
			r->bones[j].name[RIG_NAME_LEN - 1] = '\0';
			r->bones[j].parent                 = bd[j].parent;
			memcpy(r->bones[j].head, bd[j].head, sizeof(f32) * 3);
			memcpy(r->bones[j].tail, bd[j].tail, sizeof(f32) * 3);
		}
		r->nbones = nb;
		p += nb * sizeof(rig_bone_data_t);
		r->keys_cap = nk > 64 ? nk : 64;
		r->keys     = malloc(sizeof(rig_key_t) * r->keys_cap);
		memcpy(r->keys, p, sizeof(rig_key_t) * nk);
		r->nkeys = nk;
		p += nk * sizeof(rig_key_t);
	}
	rig_next_id = ((u32 *)b->buffer)[1] > rig_next_id ? ((u32 *)b->buffer)[1] : rig_next_id;
	rig_active_ = rig_nrigs > 0 ? 0 : -1;
	// Meshes are stored posed as they were when saved
	rig_evaluate((f32)tab_timeline_selected_frame);
}

// Writes the rigs for project->rigs, NULL without rigs
buffer_t *rig_export() {
	if (rig_export_buf != NULL) {
		free(rig_export_buf->buffer);
		free(rig_export_buf);
		rig_export_buf = NULL;
	}
	if (rig_nrigs == 0) {
		return NULL;
	}
	u32 size = 12;
	for (i32 i = 0; i < rig_nrigs; ++i) {
		size += 4 + RIG_NAME_LEN + RIG_OBJ_LEN + 8 + rig_list[i]->nbones * sizeof(rig_bone_data_t) + rig_list[i]->nkeys * sizeof(rig_key_t);
	}
	buffer_t *b = buffer_create(size);
	memset(b->buffer, 0, size);
	u32 *h = (u32 *)b->buffer;
	h[0]   = RIGS_MAGIC;
	h[1]   = rig_next_id;
	h[2]   = rig_nrigs;
	u8 *p  = b->buffer + 12;
	for (i32 i = 0; i < rig_nrigs; ++i) {
		rig_t *r  = rig_list[i];
		*(u32 *)p = r->id;
		p += 4;
		memcpy(p, r->name, RIG_NAME_LEN);
		p += RIG_NAME_LEN;
		if (rig_obj(r) != NULL) {
			strncpy((char *)p, r->obj->base->name, RIG_OBJ_LEN - 1);
		}
		p += RIG_OBJ_LEN;
		((u32 *)p)[0] = r->nbones;
		((u32 *)p)[1] = r->nkeys;
		p += 8;
		for (i32 j = 0; j < r->nbones; ++j) {
			rig_bone_data_t *bd = (rig_bone_data_t *)p;
			memcpy(bd->name, r->bones[j].name, RIG_NAME_LEN);
			bd->parent = r->bones[j].parent;
			memcpy(bd->head, r->bones[j].head, sizeof(f32) * 3);
			memcpy(bd->tail, r->bones[j].tail, sizeof(f32) * 3);
			p += sizeof(rig_bone_data_t);
		}
		memcpy(p, r->keys, sizeof(rig_key_t) * r->nkeys);
		p += sizeof(rig_key_t) * r->nkeys;
	}
	rig_export_buf = b;
	return b;
}

static bool rig_has_ancestor(object_t *o, object_t *ancestor) {
	for (object_t *p = o; p != NULL; p = p->parent) {
		if (p == ancestor) {
			return true;
		}
	}
	return false;
}

static bool rig_should_draw(rig_t *r) {
	mesh_object_t *ro = rig_obj(r);
	if (ro == NULL || !ro->base->visible || context_object_deselected()) {
		return false;
	}
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o = g_project->_->paint_objects->buffer[i];
		if ((o == g_context->paint_object || tab_meshes_is_selected(o)) && rig_has_ancestor(o->base, ro->base)) {
			return true;
		}
	}
	return false;
}

// Posed bones of visible selected rigs in world space as segments of 7 floats: head xyz, tail xyz, flag (0 bone, 1 relation
// line, 2 selected bone)
f32 *rig_bones_draw(i32 *count) {
	*count    = 0;
	i32 total = 0;
	for (i32 i = 0; i < rig_nrigs; ++i) {
		if (rig_should_draw(rig_list[i])) {
			total += rig_list[i]->nbones;
		}
	}
	if (total == 0) {
		return NULL;
	}
	f32 *out = malloc(sizeof(f32) * 7 * total * 2);
	i32  n   = 0;
	for (i32 ri = 0; ri < rig_nrigs; ++ri) {
		rig_t *r = rig_list[ri];
		if (!rig_should_draw(r)) {
			continue;
		}
		f32 rs[12];
		rig_update_world(r);
		rig_space(r, rs);
		for (i32 j = 0; j < r->nbones; ++j) {
			f32  m[12];
			f32 *o = &out[n++ * 7];
			rig_skin_matrix(r, j, m);
			rig_mul(rs, m, m);
			rig_xform(m, r->bones[j].head, &o[0]);
			rig_xform(m, r->bones[j].tail, &o[3]);
			o[6]  = ri == rig_active_ && j == rig_selected_bone ? 2.0f : 0.0f;
			i32 p = r->bones[j].parent;
			if (p >= 0) {
				f32 *t  = r->bones[p].tail;
				f32 *h  = r->bones[j].head;
				f32  dx = t[0] - h[0], dy = t[1] - h[1], dz = t[2] - h[2];
				if (dx * dx + dy * dy + dz * dz > 1e-8f) {
					f32 pm[12];
					rig_skin_matrix(r, p, pm);
					rig_mul(rs, pm, pm);
					o = &out[n++ * 7];
					rig_xform(pm, t, &o[0]);
					memcpy(&o[3], &out[(n - 2) * 7], sizeof(f32) * 3);
					o[6] = 1.0f;
				}
			}
		}
	}
	*count = n;
	return out;
}
