
#include "../global.h"

#define SCULPT_TOOL_QUAD_EDGE_RATIO 1.0002f
#define SCULPT_TOOL_QUAD_NORMAL_DOT 0.9f
#define SCULPT_TOOL_EXTRUDE_MIN     0.0001f

typedef struct sculpt_tool_cache_entry {
	mesh_data_t *data;
	i32          nv;
	f32         *pos; // Normalized [-1, 1] local space, 3 floats per vertex
	i32         *wid; // Welded vertex id per vertex
	f32          aabb_min[3];
	f32          aabb_max[3];
} sculpt_tool_cache_entry_t;

typedef struct sculpt_face {
	mesh_object_t *object;
	i32            obj_index;
	i32            tris[2];
	i32            tri_count;
	i32            corners[4]; // Vertex indices around CCW boundary loop
	i32            wloop[4];   // Welded vertex ids around CCW boundary loop
	i32            loop_count;
	vec4_t         world_pts[4];
} sculpt_face_t;

static sculpt_tool_cache_entry_t *_sculpt_cache       = NULL;
static i32                        _sculpt_cache_count = 0;
static bool                       _sculpt_cache_dirty = true;

static sculpt_face_t _sculpt_hover;
static bool          _sculpt_hover_valid = false;

// Live extrude drag state
static bool           _extrude_active     = false;
static mesh_object_t *_extrude_object     = NULL;
static mesh_data_t   *_extrude_prev_data  = NULL;
static f32           *_extrude_base_pos   = NULL; // Unpacked local positions of all vertices in live mesh
static i32            _extrude_vcount     = 0;
static i32            _extrude_loop_count = 0;
static i32            _extrude_cap_start  = 0;
static i32            _extrude_side_start = 0;
static vec4_t         _extrude_origin;       // Face center in world space
static vec4_t         _extrude_world_normal; // Unit face normal in world space
static vec4_t         _extrude_local_step;   // Unpacked local displacement per 1 world unit along world normal
static f32            _extrude_t0       = 0.0f;
static f32            _extrude_dist     = 0.0f;
static f32            _extrude_start_my = 0.0f;
static vec4_t         _extrude_base_world[4];
static vec4_t         _extrude_cap_world[4];

bool ops_tool_is_sculpt_tool(i32 tool) {
	return tool == TOOL_TYPE_SUBDIVIDE || tool == TOOL_TYPE_EXTRUDE;
}

bool ops_sculpt_tool_is_extruding(mesh_object_t *o) {
	if (!_extrude_active) {
		return false;
	}
	return o == NULL || o == _extrude_object;
}

static void _sculpt_cache_clear() {
	for (i32 i = 0; i < _sculpt_cache_count; ++i) {
		free(_sculpt_cache[i].pos);
		free(_sculpt_cache[i].wid);
	}
	free(_sculpt_cache);
	_sculpt_cache       = NULL;
	_sculpt_cache_count = 0;
	_sculpt_cache_dirty = true;
}

void ops_sculpt_tool_invalidate_cache() {
	_sculpt_cache_dirty = true;
}

static i16 *_sculpt_weld_va0 = NULL;

static int _sculpt_weld_cmp(const void *a, const void *b) {
	i32  ia = *(const i32 *)a;
	i32  ib = *(const i32 *)b;
	i16 *pa = _sculpt_weld_va0 + ia * 4;
	i16 *pb = _sculpt_weld_va0 + ib * 4;
	for (i32 k = 0; k < 3; ++k) {
		if (pa[k] != pb[k]) {
			return pa[k] < pb[k] ? -1 : 1;
		}
	}
	return ia - ib;
}

static i32 *_sculpt_build_weld(i16_array_t *va0, i32 nv) {
	i32 *order = malloc(sizeof(i32) * (nv > 0 ? nv : 1));
	i32 *wid   = malloc(sizeof(i32) * (nv > 0 ? nv : 1));
	for (i32 i = 0; i < nv; ++i) {
		order[i] = i;
	}
	_sculpt_weld_va0 = va0->buffer;
	qsort(order, nv, sizeof(i32), _sculpt_weld_cmp);
	_sculpt_weld_va0 = NULL;
	i32 cur          = 0;
	for (i32 i = 0; i < nv; ++i) {
		if (i > 0) {
			i16 *p0 = va0->buffer + order[i - 1] * 4;
			i16 *p1 = va0->buffer + order[i] * 4;
			if (p0[0] == p1[0] && p0[1] == p1[1] && p0[2] == p1[2]) {
				wid[order[i]] = wid[order[i - 1]];
				continue;
			}
		}
		wid[order[i]] = cur++;
	}
	free(order);
	return wid;
}

static void _sculpt_cache_ensure() {
	mesh_object_t_array_t *objects = g_project->_->paint_objects;
	bool                   valid   = !_sculpt_cache_dirty && _sculpt_cache != NULL && _sculpt_cache_count == objects->length;
	for (i32 i = 0; valid && i < objects->length; ++i) {
		if (_sculpt_cache[i].data != objects->buffer[i]->data) {
			valid = false;
		}
	}
	if (valid) {
		return;
	}

	_sculpt_cache_clear();
	_sculpt_cache_count = objects->length;
	_sculpt_cache       = calloc(_sculpt_cache_count > 0 ? _sculpt_cache_count : 1, sizeof(sculpt_tool_cache_entry_t));
	for (i32 i = 0; i < objects->length; ++i) {
		mesh_object_t             *o = objects->buffer[i];
		sculpt_tool_cache_entry_t *e = &_sculpt_cache[i];
		e->data                      = o->data;
		if (o->data == NULL || o->data->vertex_arrays->length == 0) {
			continue;
		}
		i16_array_t *va0 = o->data->vertex_arrays->buffer[0]->values;
		i32          nv  = va0->length / 4;
		e->nv            = nv;
		if (nv == 0) {
			continue;
		}
		e->pos = malloc(sizeof(f32) * 3 * nv);
		if (!sculpt_read_object_positions(o, e->pos)) {
			for (i32 v = 0; v < nv; ++v) {
				e->pos[v * 3]     = va0->buffer[v * 4] / 32767.0f;
				e->pos[v * 3 + 1] = va0->buffer[v * 4 + 1] / 32767.0f;
				e->pos[v * 3 + 2] = va0->buffer[v * 4 + 2] / 32767.0f;
			}
		}
		e->wid         = _sculpt_build_weld(va0, nv);
		e->aabb_min[0] = e->aabb_max[0] = e->pos[0];
		e->aabb_min[1] = e->aabb_max[1] = e->pos[1];
		e->aabb_min[2] = e->aabb_max[2] = e->pos[2];
		for (i32 v = 1; v < nv; ++v) {
			for (i32 k = 0; k < 3; ++k) {
				f32 c = e->pos[v * 3 + k];
				if (c < e->aabb_min[k])
					e->aabb_min[k] = c;
				if (c > e->aabb_max[k])
					e->aabb_max[k] = c;
			}
		}
	}
	_sculpt_cache_dirty = false;
}

static inline vec4_t _sculpt_get_pos(const f32 *pos, i32 v) {
	return (vec4_t){pos[v * 3], pos[v * 3 + 1], pos[v * 3 + 2], 1.0f};
}

static inline f32 _sculpt_dist2(vec4_t a, vec4_t b) {
	f32 dx = a.x - b.x;
	f32 dy = a.y - b.y;
	f32 dz = a.z - b.z;
	return dx * dx + dy * dy + dz * dz;
}

static bool _sculpt_ray_aabb(vec4_t ro, vec4_t rd, const f32 *mn, const f32 *mx) {
	f32 tmin = 0.0f;
	f32 tmax = 1e30f;
	f32 o[3] = {ro.x, ro.y, ro.z};
	f32 d[3] = {rd.x, rd.y, rd.z};
	for (i32 k = 0; k < 3; ++k) {
		if (fabsf(d[k]) < 1e-8f) {
			if (o[k] < mn[k] - 1e-4f || o[k] > mx[k] + 1e-4f) {
				return false;
			}
		}
		else {
			f32 inv = 1.0f / d[k];
			f32 t0  = (mn[k] - 1e-4f - o[k]) * inv;
			f32 t1  = (mx[k] + 1e-4f - o[k]) * inv;
			if (t0 > t1) {
				f32 tmp = t0;
				t0      = t1;
				t1      = tmp;
			}
			if (t0 > tmin)
				tmin = t0;
			if (t1 < tmax)
				tmax = t1;
			if (tmax < tmin) {
				return false;
			}
		}
	}
	return true;
}

static f32 _sculpt_mat3_det(mat4_t m) {
	return m.m00 * (m.m11 * m.m22 - m.m12 * m.m21) - m.m01 * (m.m10 * m.m22 - m.m12 * m.m20) + m.m02 * (m.m10 * m.m21 - m.m11 * m.m20);
}

static bool _sculpt_uv_same(i16_array_t *va2, i32 a, i32 b) {
	return abs(va2->buffer[a * 2] - va2->buffer[b * 2]) <= 2 && abs(va2->buffer[a * 2 + 1] - va2->buffer[b * 2 + 1]) <= 2;
}

// Assemble the hovered face (quad if paired and in Quad mode, otherwise single triangle)
static void _sculpt_assemble_face(i32 obj_index, i32 hit_tri, sculpt_face_t *out) {
	mesh_object_t             *o    = g_project->_->paint_objects->buffer[obj_index];
	sculpt_tool_cache_entry_t *ce   = &_sculpt_cache[obj_index];
	u32_array_t               *inda = o->data->index_array;
	i16_array_t               *va2  = o->data->vertex_arrays->buffer[2]->values;
	i32                        nt   = inda->length / 3;

	out->object     = o;
	out->obj_index  = obj_index;
	out->tris[0]    = hit_tri;
	out->tri_count  = 1;
	out->loop_count = 3;
	for (i32 k = 0; k < 3; ++k) {
		i32 vi          = inda->buffer[hit_tri * 3 + k];
		out->corners[k] = vi;
		out->wloop[k]   = ce->wid[vi];
	}

	if (ops_sculpt_tool_mode == 0 && nt >= 2) {
		i32    v0[3] = {out->corners[0], out->corners[1], out->corners[2]};
		i32    w0[3] = {out->wloop[0], out->wloop[1], out->wloop[2]};
		vec4_t p0[3] = {_sculpt_get_pos(ce->pos, v0[0]), _sculpt_get_pos(ce->pos, v0[1]), _sculpt_get_pos(ce->pos, v0[2])};
		f32    l2[3] = {_sculpt_dist2(p0[0], p0[1]), _sculpt_dist2(p0[1], p0[2]), _sculpt_dist2(p0[2], p0[0])};

		// Identify strictly longest edge of hit_tri (the quad diagonal)
		i32 best_k = 0;
		if (l2[1] > l2[best_k])
			best_k = 1;
		if (l2[2] > l2[best_k])
			best_k = 2;
		i32 k1 = (best_k + 1) % 3;
		i32 k2 = (best_k + 2) % 3;

		if (l2[best_k] > l2[k1] * SCULPT_TOOL_QUAD_EDGE_RATIO && l2[best_k] > l2[k2] * SCULPT_TOOL_QUAD_EDGE_RATIO) {
			i32 wu = w0[best_k];
			i32 wv = w0[k1];
			i32 vu = v0[best_k];
			i32 vv = v0[k1];

			i32 mate      = -1;
			i32 mate_u    = -1;
			i32 mate_v    = -1;
			i32 mate_opp  = -1;
			i32 mate_hits = 0;

			for (i32 t = 0; t < nt; ++t) {
				if (t == hit_tri) {
					continue;
				}
				i32 tv[3] = {inda->buffer[t * 3], inda->buffer[t * 3 + 1], inda->buffer[t * 3 + 2]};
				i32 tw[3] = {ce->wid[tv[0]], ce->wid[tv[1]], ce->wid[tv[2]]};
				for (i32 ek = 0; ek < 3; ++ek) {
					i32 en = (ek + 1) % 3;
					if (tw[ek] == wv && tw[en] == wu) {
						mate     = t;
						mate_v   = tv[ek];
						mate_u   = tv[en];
						mate_opp = tv[(ek + 2) % 3];
						mate_hits++;
						break;
					}
				}
			}

			if (mate_hits == 1 && ce->wid[mate_opp] != w0[k2] && _sculpt_uv_same(va2, vu, mate_u) && _sculpt_uv_same(va2, vv, mate_v)) {
				vec4_t pm_u   = _sculpt_get_pos(ce->pos, mate_u);
				vec4_t pm_v   = _sculpt_get_pos(ce->pos, mate_v);
				vec4_t pm_opp = _sculpt_get_pos(ce->pos, mate_opp);
				f32    d_diag = _sculpt_dist2(pm_u, pm_v);
				f32    d_a    = _sculpt_dist2(pm_v, pm_opp);
				f32    d_b    = _sculpt_dist2(pm_opp, pm_u);

				if (d_diag > d_a * SCULPT_TOOL_QUAD_EDGE_RATIO && d_diag > d_b * SCULPT_TOOL_QUAD_EDGE_RATIO) {
					vec4_t n0 = vec4_cross(vec4_sub(p0[1], p0[0]), vec4_sub(p0[2], p0[0]));
					vec4_t n1 = vec4_cross(vec4_sub(pm_u, pm_v), vec4_sub(pm_opp, pm_v));
					n0.w      = 0.0f;
					n1.w      = 0.0f;
					if (vec4_len(n0) > 1e-8f && vec4_len(n1) > 1e-8f) {
						n0 = vec4_norm(n0);
						n1 = vec4_norm(n1);
						if (vec4_dot(n0, n1) > SCULPT_TOOL_QUAD_NORMAL_DOT) {
							// Check convexity of quad (u, mate_opp, v, opp0)
							vec4_t navg   = vec4_norm(vec4_add(n0, n1));
							vec4_t q[4]   = {p0[best_k], pm_opp, p0[k1], p0[k2]};
							bool   convex = true;
							for (i32 i = 0; i < 4; ++i) {
								vec4_t e0 = vec4_sub(q[(i + 1) % 4], q[i]);
								vec4_t e1 = vec4_sub(q[(i + 2) % 4], q[(i + 1) % 4]);
								if (vec4_dot(vec4_cross(e0, e1), navg) <= 0.0f) {
									convex = false;
									break;
								}
							}
							if (convex) {
								out->tris[1]    = mate;
								out->tri_count  = 2;
								out->loop_count = 4;
								out->corners[0] = vu;
								out->corners[1] = mate_opp;
								out->corners[2] = vv;
								out->corners[3] = v0[k2];
								for (i32 i = 0; i < 4; ++i) {
									out->wloop[i] = ce->wid[out->corners[i]];
								}
							}
						}
					}
				}
			}
		}
	}

	mat4_t m = o->base->transform->world_unpack;
	for (i32 i = 0; i < out->loop_count; ++i) {
		out->world_pts[i] = vec4_apply_mat4(_sculpt_get_pos(ce->pos, out->corners[i]), m);
	}
}

static bool _sculpt_pick_face(sculpt_face_t *out) {
	ray_t *ray = raycast_get_ray(mouse_view_x(), mouse_view_y(), scene_camera);
	if (ray == NULL) {
		return false;
	}
	vec4_t ray_o = ray->origin;
	vec4_t ray_d = vec4_norm(ray->dir);
	free(ray);

	_sculpt_cache_ensure();

	i32 best_obj = -1;
	i32 best_tri = -1;
	f32 best_t   = 1e30f;

	mesh_object_t_array_t *objects = g_project->_->paint_objects;
	for (i32 oi = 0; oi < objects->length; ++oi) {
		mesh_object_t             *o  = objects->buffer[oi];
		sculpt_tool_cache_entry_t *ce = &_sculpt_cache[oi];
		if (!o->base->visible || o->data == NULL || ce->pos == NULL || o->data->index_array->length < 3) {
			continue;
		}
		mat4_t m     = o->base->transform->world_unpack;
		mat4_t inv_m = mat4_inv(m);
		vec4_t lo    = vec4_apply_mat4((vec4_t){ray_o.x, ray_o.y, ray_o.z, 1.0f}, inv_m);
		vec4_t lend  = vec4_apply_mat4((vec4_t){ray_o.x + ray_d.x, ray_o.y + ray_d.y, ray_o.z + ray_d.z, 1.0f}, inv_m);
		vec4_t ld    = vec4_sub(lend, lo);
		ld.w         = 0.0f;

		if (!_sculpt_ray_aabb(lo, ld, ce->aabb_min, ce->aabb_max)) {
			continue;
		}

		bool         cull = g_context->cull_backfaces;
		bool         flip = _sculpt_mat3_det(m) < 0.0f;
		u32_array_t *inda = o->data->index_array;
		i32          nt   = inda->length / 3;
		const f32   *pos  = ce->pos;

		for (i32 t = 0; t < nt; ++t) {
			i32 i0 = inda->buffer[t * 3] * 3;
			i32 i1 = inda->buffer[t * 3 + 1] * 3;
			i32 i2 = inda->buffer[t * 3 + 2] * 3;

			f32 p0x = pos[i0], p0y = pos[i0 + 1], p0z = pos[i0 + 2];
			f32 e1x = pos[i1] - p0x, e1y = pos[i1 + 1] - p0y, e1z = pos[i1 + 2] - p0z;
			f32 e2x = pos[i2] - p0x, e2y = pos[i2 + 1] - p0y, e2z = pos[i2 + 2] - p0z;

			// h = cross(ld, e2)
			f32 hx = ld.y * e2z - ld.z * e2y;
			f32 hy = ld.z * e2x - ld.x * e2z;
			f32 hz = ld.x * e2y - ld.y * e2x;
			f32 a  = e1x * hx + e1y * hy + e1z * hz;

			if (cull) {
				if (flip ? (a >= -1e-8f) : (a <= 1e-8f)) {
					continue;
				}
			}
			else if (fabsf(a) < 1e-8f) {
				continue;
			}

			f32 inv_a = 1.0f / a;
			f32 sx    = lo.x - p0x;
			f32 sy    = lo.y - p0y;
			f32 sz    = lo.z - p0z;
			f32 u     = inv_a * (sx * hx + sy * hy + sz * hz);
			if (u < 0.0f || u > 1.0f) {
				continue;
			}

			// q = cross(s, e1)
			f32 qx = sy * e1z - sz * e1y;
			f32 qy = sz * e1x - sx * e1z;
			f32 qz = sx * e1y - sy * e1x;
			f32 v  = inv_a * (ld.x * qx + ld.y * qy + ld.z * qz);
			if (v < 0.0f || u + v > 1.0f) {
				continue;
			}

			f32 hit_t = inv_a * (e2x * qx + e2y * qy + e2z * qz);
			if (hit_t > 1e-5f && hit_t < best_t) {
				best_t   = hit_t;
				best_obj = oi;
				best_tri = t;
			}
		}
	}

	if (best_obj < 0) {
		return false;
	}
	_sculpt_assemble_face(best_obj, best_tri, out);
	return true;
}

static inline i16 _sculpt_pack_i16(f32 v) {
	f32 s = v * 32767.0f;
	if (s < -32767.0f)
		s = -32767.0f;
	if (s > 32767.0f)
		s = 32767.0f;
	return (i16)roundf(s);
}

static inline i16 _sculpt_pack_uv(f32 v) {
	f32 s = v * 32767.0f;
	if (s < 0.0f)
		s = 0.0f;
	if (s > 32767.0f)
		s = 32767.0f;
	return (i16)roundf(s);
}

static mesh_data_t *_sculpt_build_mesh_data(char *name, const f32 *pos, const f32 *uv, i32 vcount, const u32 *ind, i32 icount, f32 *out_scale) {
	f32 max_abs = 1e-4f;
	for (i32 i = 0; i < vcount * 3; ++i) {
		f32 a = fabsf(pos[i]);
		if (a > max_abs) {
			max_abs = a;
		}
	}
	f32          inv      = 1.0f / max_abs;
	i16_array_t *va0      = i16_array_create(vcount * 4);
	i16_array_t *va1      = i16_array_create(vcount * 2);
	i16_array_t *va2      = i16_array_create(vcount * 2);
	u32_array_t *new_inda = u32_array_create(icount);

	for (i32 i = 0; i < vcount; ++i) {
		va0->buffer[i * 4]     = _sculpt_pack_i16(pos[i * 3] * inv);
		va0->buffer[i * 4 + 1] = _sculpt_pack_i16(pos[i * 3 + 1] * inv);
		va0->buffer[i * 4 + 2] = _sculpt_pack_i16(pos[i * 3 + 2] * inv);
		va0->buffer[i * 4 + 3] = 32767;
		va1->buffer[i * 2]     = 0;
		va1->buffer[i * 2 + 1] = 0;
		va2->buffer[i * 2]     = _sculpt_pack_uv(uv[i * 2]);
		va2->buffer[i * 2 + 1] = _sculpt_pack_uv(uv[i * 2 + 1]);
	}
	memcpy(new_inda->buffer, ind, (size_t)icount * sizeof(u32));

	mesh_data_t *raw   = calloc(1, sizeof(mesh_data_t));
	raw->name          = string_copy(name);
	raw->vertex_arrays = any_array_create_from_raw(
	    (void *[]){
	        vertex_array_create("pos", "short4norm", va0),
	        vertex_array_create("nor", "short2norm", va1),
	        vertex_array_create("tex", "short2norm", va2),
	    },
	    3);
	raw->index_array = new_inda;
	raw->scale_pos   = max_abs;
	raw->scale_tex   = 1.0f;

	mesh_data_t *md    = mesh_data_create(raw);
	md->_->owns_arrays = true;
	if (out_scale != NULL) {
		*out_scale = max_abs;
	}
	return md;
}

static void _sculpt_finish_edit(mesh_object_t *o, mesh_data_t *prev_data, char *undo_name, bool unwrap) {
	gpu_texture_t *current = _draw_current;
	bool           in_use  = gpu_in_use;
	if (in_use) {
		draw_end();
	}

	mesh_object_t_array_t *one = any_array_create_from_raw((void *[]){o}, 1);
	ops_mesh_calc_normals(one, true);
	if (unwrap) {
		ops_mesh_uv_unwrap(one);
	}
	array_delete(one);

	ops_mesh_sync_scale_world(o->data);
	ops_mesh_merge(NULL);
	sculpt_sync_objects();

	ops_uv_uvmap_cached       = false;
	ops_uv_trianglemap_cached = false;
	ops_uv_seammap_cached     = false;
	ops_uv_dilatemap_cached   = false;
	ops_uv_cache_uv_map();

	if (in_use) {
		draw_begin(current, false, 0);
	}

	history_edit_mesh(o, prev_data, undo_name);
	ops_sculpt_tool_invalidate_cache();
	render_path_raytrace_ready = false;
	context_select_paint_object(o);
	g_context->ddirty = 2;
	ui_dock_redraw(TAB_AREA_SIDEBAR0);
}

// Face Subdivide

typedef struct sculpt_subdiv_mid {
	i32 va;
	i32 vb;
	i32 mid;
} sculpt_subdiv_mid_t;

typedef struct sculpt_subdiv_buf {
	f32                *pos;
	f32                *uv;
	i32                 vcount;
	i32                 vcap;
	u32                *ind;
	i32                 icount;
	i32                 icap;
	sculpt_subdiv_mid_t mids[64];
	i32                 mid_count;
} sculpt_subdiv_buf_t;

static i32 _sculpt_subdiv_add_vert(sculpt_subdiv_buf_t *b, f32 x, f32 y, f32 z, f32 u, f32 v) {
	if (b->vcount == b->vcap) {
		b->vcap = b->vcap == 0 ? 256 : b->vcap * 2;
		b->pos  = realloc(b->pos, (size_t)b->vcap * 3 * sizeof(f32));
		b->uv   = realloc(b->uv, (size_t)b->vcap * 2 * sizeof(f32));
	}
	i32 i             = b->vcount++;
	b->pos[i * 3]     = x;
	b->pos[i * 3 + 1] = y;
	b->pos[i * 3 + 2] = z;
	b->uv[i * 2]      = u;
	b->uv[i * 2 + 1]  = v;
	return i;
}

static void _sculpt_subdiv_add_tri(sculpt_subdiv_buf_t *b, u32 v0, u32 v1, u32 v2) {
	if (b->icount + 3 > b->icap) {
		b->icap = b->icap == 0 ? 768 : b->icap * 2;
		b->ind  = realloc(b->ind, (size_t)b->icap * sizeof(u32));
	}
	b->ind[b->icount++] = v0;
	b->ind[b->icount++] = v1;
	b->ind[b->icount++] = v2;
}

static i32 _sculpt_subdiv_mid(sculpt_subdiv_buf_t *b, i32 va, i32 vb) {
	i32 lo = va < vb ? va : vb;
	i32 hi = va < vb ? vb : va;
	for (i32 i = 0; i < b->mid_count; ++i) {
		if (b->mids[i].va == lo && b->mids[i].vb == hi) {
			return b->mids[i].mid;
		}
	}
	f32 x = (b->pos[lo * 3] + b->pos[hi * 3]) * 0.5f;
	f32 y = (b->pos[lo * 3 + 1] + b->pos[hi * 3 + 1]) * 0.5f;
	f32 z = (b->pos[lo * 3 + 2] + b->pos[hi * 3 + 2]) * 0.5f;
	f32 u = (b->uv[lo * 2] + b->uv[hi * 2]) * 0.5f;
	f32 v = (b->uv[lo * 2 + 1] + b->uv[hi * 2 + 1]) * 0.5f;
	i32 m = _sculpt_subdiv_add_vert(b, x, y, z, u, v);
	if (b->mid_count < 64) {
		b->mids[b->mid_count++] = (sculpt_subdiv_mid_t){lo, hi, m};
	}
	return m;
}

static void _sculpt_do_subdivide(sculpt_face_t *face) {
	mesh_object_t *o = face->object;
	if (o == NULL || o->data == NULL) {
		return;
	}
	_sculpt_cache_ensure();
	sculpt_tool_cache_entry_t *ce = &_sculpt_cache[face->obj_index];
	if (ce->data != o->data || ce->pos == NULL) {
		return;
	}
	ops_mesh_unshare_data(o);
	nodes_mesh_remove(o);

	mesh_data_t *prev_data = o->data;
	i16_array_t *va2       = prev_data->vertex_arrays->buffer[2]->values;
	u32_array_t *inda      = prev_data->index_array;
	i32          nv        = ce->nv;
	i32          nt        = inda->length / 3;
	f32          scale_pos = prev_data->scale_pos;

	sculpt_subdiv_buf_t buf = {0};
	buf.vcap                = nv + 32;
	buf.pos                 = malloc((size_t)buf.vcap * 3 * sizeof(f32));
	buf.uv                  = malloc((size_t)buf.vcap * 2 * sizeof(f32));
	buf.icap                = inda->length + 64;
	buf.ind                 = malloc((size_t)buf.icap * sizeof(u32));

	for (i32 i = 0; i < nv; ++i) {
		_sculpt_subdiv_add_vert(&buf, ce->pos[i * 3] * scale_pos, ce->pos[i * 3 + 1] * scale_pos, ce->pos[i * 3 + 2] * scale_pos, va2->buffer[i * 2] / 32767.0f,
		                        va2->buffer[i * 2 + 1] / 32767.0f);
	}

	// Boundary edges of the selected face (in welded vertex ids)
	i32 K = face->loop_count;
	i32 bnd_lo[4];
	i32 bnd_hi[4];
	for (i32 e = 0; e < K; ++e) {
		i32 wa    = face->wloop[e];
		i32 wb    = face->wloop[(e + 1) % K];
		bnd_lo[e] = wa < wb ? wa : wb;
		bnd_hi[e] = wa < wb ? wb : wa;
	}

	// Subdivide the selected face itself
	if (K == 4) {
		i32 c0 = face->corners[0];
		i32 c1 = face->corners[1];
		i32 c2 = face->corners[2];
		i32 c3 = face->corners[3];
		i32 m0 = _sculpt_subdiv_mid(&buf, c0, c1);
		i32 m1 = _sculpt_subdiv_mid(&buf, c1, c2);
		i32 m2 = _sculpt_subdiv_mid(&buf, c2, c3);
		i32 m3 = _sculpt_subdiv_mid(&buf, c3, c0);
		f32 cx = (buf.pos[c0 * 3] + buf.pos[c1 * 3] + buf.pos[c2 * 3] + buf.pos[c3 * 3]) * 0.25f;
		f32 cy = (buf.pos[c0 * 3 + 1] + buf.pos[c1 * 3 + 1] + buf.pos[c2 * 3 + 1] + buf.pos[c3 * 3 + 1]) * 0.25f;
		f32 cz = (buf.pos[c0 * 3 + 2] + buf.pos[c1 * 3 + 2] + buf.pos[c2 * 3 + 2] + buf.pos[c3 * 3 + 2]) * 0.25f;
		f32 cu = (buf.uv[c0 * 2] + buf.uv[c1 * 2] + buf.uv[c2 * 2] + buf.uv[c3 * 2]) * 0.25f;
		f32 cv = (buf.uv[c0 * 2 + 1] + buf.uv[c1 * 2 + 1] + buf.uv[c2 * 2 + 1] + buf.uv[c3 * 2 + 1]) * 0.25f;
		i32 cc = _sculpt_subdiv_add_vert(&buf, cx, cy, cz, cu, cv);

		// 4 sub-quads (8 triangles)
		_sculpt_subdiv_add_tri(&buf, c0, m0, cc);
		_sculpt_subdiv_add_tri(&buf, c0, cc, m3);
		_sculpt_subdiv_add_tri(&buf, m0, c1, m1);
		_sculpt_subdiv_add_tri(&buf, m0, m1, cc);
		_sculpt_subdiv_add_tri(&buf, cc, m1, c2);
		_sculpt_subdiv_add_tri(&buf, cc, c2, m2);
		_sculpt_subdiv_add_tri(&buf, m3, cc, m2);
		_sculpt_subdiv_add_tri(&buf, m3, m2, c3);
	}
	else {
		i32 c0 = face->corners[0];
		i32 c1 = face->corners[1];
		i32 c2 = face->corners[2];
		i32 m0 = _sculpt_subdiv_mid(&buf, c0, c1);
		i32 m1 = _sculpt_subdiv_mid(&buf, c1, c2);
		i32 m2 = _sculpt_subdiv_mid(&buf, c2, c0);
		_sculpt_subdiv_add_tri(&buf, c0, m0, m2);
		_sculpt_subdiv_add_tri(&buf, m0, c1, m1);
		_sculpt_subdiv_add_tri(&buf, m2, m1, c2);
		_sculpt_subdiv_add_tri(&buf, m0, m1, m2);
	}

	// Copy all other triangles, splitting neighbors along shared boundary edges to prevent T-junctions
	for (i32 t = 0; t < nt; ++t) {
		if (t == face->tris[0] || (face->tri_count == 2 && t == face->tris[1])) {
			continue;
		}
		i32 v[3]   = {inda->buffer[t * 3], inda->buffer[t * 3 + 1], inda->buffer[t * 3 + 2]};
		i32 w[3]   = {ce->wid[v[0]], ce->wid[v[1]], ce->wid[v[2]]};
		i32 mid[3] = {-1, -1, -1};
		i32 nsplit = 0;
		for (i32 k = 0; k < 3; ++k) {
			i32 wa = w[k];
			i32 wb = w[(k + 1) % 3];
			i32 lo = wa < wb ? wa : wb;
			i32 hi = wa < wb ? wb : wa;
			for (i32 e = 0; e < K; ++e) {
				if (lo == bnd_lo[e] && hi == bnd_hi[e]) {
					mid[k] = _sculpt_subdiv_mid(&buf, v[k], v[(k + 1) % 3]);
					nsplit++;
					break;
				}
			}
		}

		if (nsplit == 0) {
			_sculpt_subdiv_add_tri(&buf, v[0], v[1], v[2]);
		}
		else if (nsplit == 1) {
			i32 k  = mid[0] >= 0 ? 0 : (mid[1] >= 0 ? 1 : 2);
			i32 k1 = (k + 1) % 3;
			i32 k2 = (k + 2) % 3;
			_sculpt_subdiv_add_tri(&buf, v[k], mid[k], v[k2]);
			_sculpt_subdiv_add_tri(&buf, mid[k], v[k1], v[k2]);
		}
		else if (nsplit == 2) {
			i32 k  = mid[0] < 0 ? 0 : (mid[1] < 0 ? 1 : 2); // Unsplit edge
			i32 k1 = (k + 1) % 3;
			i32 k2 = (k + 2) % 3;
			_sculpt_subdiv_add_tri(&buf, mid[k1], v[k2], mid[k2]);
			vec4_t pa = _sculpt_get_pos(buf.pos, v[k]);
			vec4_t pb = _sculpt_get_pos(buf.pos, v[k1]);
			vec4_t pc = _sculpt_get_pos(buf.pos, mid[k1]);
			vec4_t pd = _sculpt_get_pos(buf.pos, mid[k2]);
			if (_sculpt_dist2(pa, pc) <= _sculpt_dist2(pb, pd)) {
				_sculpt_subdiv_add_tri(&buf, v[k], v[k1], mid[k1]);
				_sculpt_subdiv_add_tri(&buf, v[k], mid[k1], mid[k2]);
			}
			else {
				_sculpt_subdiv_add_tri(&buf, v[k], v[k1], mid[k2]);
				_sculpt_subdiv_add_tri(&buf, v[k1], mid[k1], mid[k2]);
			}
		}
		else {
			_sculpt_subdiv_add_tri(&buf, v[0], mid[0], mid[2]);
			_sculpt_subdiv_add_tri(&buf, mid[0], v[1], mid[1]);
			_sculpt_subdiv_add_tri(&buf, mid[2], mid[1], v[2]);
			_sculpt_subdiv_add_tri(&buf, mid[0], mid[1], mid[2]);
		}
	}

	mesh_data_t *new_data = _sculpt_build_mesh_data(o->base->name, buf.pos, buf.uv, buf.vcount, buf.ind, buf.icount, NULL);
	free(buf.pos);
	free(buf.uv);
	free(buf.ind);

	mesh_object_set_data(o, new_data);
	_sculpt_finish_edit(o, prev_data, tr("Subdivide"), false);
}

// ============================================================
// Face Extrude
// ============================================================

static f32 _sculpt_extrude_ray_t() {
	ray_t *ray = raycast_get_ray(mouse_view_x(), mouse_view_y(), scene_camera);
	if (ray == NULL) {
		return _extrude_t0 + _extrude_dist;
	}
	vec4_t origin = ray->origin;
	vec4_t dir    = vec4_norm(ray->dir);
	free(ray);

	vec4_t n     = _extrude_world_normal;
	f32    b     = vec4_dot(dir, n);
	f32    denom = 1.0f - b * b;
	if (denom < 0.01f) {
		camera_object_t *cam   = scene_camera;
		bool             ortho = cam->p.m[15] != 0.0f;
		f32              depth = ortho ? 1.0f : vec4_dist(mat4_get_loc(cam->base->transform->world), _extrude_origin);
		return _extrude_t0 + (_extrude_start_my - mouse_view_y()) * 2.0f * depth / (cam->p.m[5] * sys_h());
	}
	vec4_t w0 = vec4_sub(_extrude_origin, origin);
	return (b * vec4_dot(dir, w0) - vec4_dot(n, w0)) / denom;
}

static void _sculpt_extrude_apply_dist(f32 dist) {
	_extrude_dist       = dist;
	mesh_object_t *o    = _extrude_object;
	mesh_data_t   *data = o->data;
	i32            K    = _extrude_loop_count;

	f32 dx = _extrude_local_step.x * dist;
	f32 dy = _extrude_local_step.y * dist;
	f32 dz = _extrude_local_step.z * dist;

	f32 max_abs = 1e-4f;
	for (i32 i = 0; i < _extrude_vcount; ++i) {
		f32 x = _extrude_base_pos[i * 3];
		f32 y = _extrude_base_pos[i * 3 + 1];
		f32 z = _extrude_base_pos[i * 3 + 2];
		if (i >= _extrude_cap_start && i < _extrude_cap_start + K) {
			x += dx;
			y += dy;
			z += dz;
		}
		else if (i >= _extrude_side_start) {
			i32 local = (i - _extrude_side_start) % 4;
			if (local == 2 || local == 3) {
				x += dx;
				y += dy;
				z += dz;
			}
		}
		if (fabsf(x) > max_abs)
			max_abs = fabsf(x);
		if (fabsf(y) > max_abs)
			max_abs = fabsf(y);
		if (fabsf(z) > max_abs)
			max_abs = fabsf(z);
	}

	f32          inv = 1.0f / max_abs;
	i16_array_t *va0 = data->vertex_arrays->buffer[0]->values;
	i16_array_t *va1 = data->vertex_arrays->buffer[1]->values;

	for (i32 i = 0; i < _extrude_vcount; ++i) {
		f32 x = _extrude_base_pos[i * 3];
		f32 y = _extrude_base_pos[i * 3 + 1];
		f32 z = _extrude_base_pos[i * 3 + 2];
		if (i >= _extrude_cap_start && i < _extrude_cap_start + K) {
			x += dx;
			y += dy;
			z += dz;
		}
		else if (i >= _extrude_side_start) {
			i32 local = (i - _extrude_side_start) % 4;
			if (local == 2 || local == 3) {
				x += dx;
				y += dy;
				z += dz;
			}
		}
		va0->buffer[i * 4]     = _sculpt_pack_i16(x * inv);
		va0->buffer[i * 4 + 1] = _sculpt_pack_i16(y * inv);
		va0->buffer[i * 4 + 2] = _sculpt_pack_i16(z * inv);
	}

	// Update side wall normals for smooth non-sculpt shading during drag
	for (i32 e = 0; e < K; ++e) {
		i32    s0 = _extrude_side_start + e * 4;
		vec4_t a  = {_extrude_base_pos[s0 * 3], _extrude_base_pos[s0 * 3 + 1], _extrude_base_pos[s0 * 3 + 2], 0.0f};
		vec4_t b  = {_extrude_base_pos[(s0 + 1) * 3], _extrude_base_pos[(s0 + 1) * 3 + 1], _extrude_base_pos[(s0 + 1) * 3 + 2], 0.0f};
		vec4_t c  = {b.x + dx, b.y + dy, b.z + dz, 0.0f};
		vec4_t sn = vec4_cross(vec4_sub(b, a), vec4_sub(c, a));
		sn.w      = 0.0f;
		if (vec4_len(sn) > 1e-8f) {
			sn = vec4_norm(sn);
			for (i32 k = 0; k < 4; ++k) {
				i32 vi                  = s0 + k;
				va1->buffer[vi * 2]     = _sculpt_pack_i16(sn.x);
				va1->buffer[vi * 2 + 1] = _sculpt_pack_i16(sn.y);
				va0->buffer[vi * 4 + 3] = _sculpt_pack_i16(sn.z);
			}
		}
	}

	data->scale_pos                 = max_abs;
	o->base->transform->scale_world = max_abs;
	transform_build_matrix(o->base->transform);
	mesh_data_build_vertices(data->_->vertex_buffer, data->vertex_arrays);

	mat4_t wmat = o->base->transform->world;
	for (i32 i = 0; i < K; ++i) {
		i32    ci              = _extrude_cap_start + i;
		vec4_t bp              = {_extrude_base_pos[ci * 3], _extrude_base_pos[ci * 3 + 1], _extrude_base_pos[ci * 3 + 2], 1.0f};
		vec4_t cp              = {bp.x + dx, bp.y + dy, bp.z + dz, 1.0f};
		_extrude_base_world[i] = vec4_apply_mat4(bp, wmat);
		_extrude_cap_world[i]  = vec4_apply_mat4(cp, wmat);
	}
	g_context->ddirty = 2;
}

static void _sculpt_extrude_free() {
	free(_extrude_base_pos);
	_extrude_base_pos  = NULL;
	_extrude_object    = NULL;
	_extrude_prev_data = NULL;
	_extrude_active    = false;
}

static void _sculpt_extrude_cancel() {
	if (!_extrude_active) {
		return;
	}
	mesh_object_t *o    = _extrude_object;
	mesh_data_t   *live = o->data;
	mesh_data_t   *prev = _extrude_prev_data;
	_sculpt_extrude_free();
	mesh_object_set_data(o, prev);
	ops_mesh_sync_scale_world(prev);
	ops_mesh_delete_data_uncache(live);
	g_context->ddirty = 2;
}

static void _sculpt_extrude_commit() {
	if (!_extrude_active) {
		return;
	}
	if (fabsf(_extrude_dist) < SCULPT_TOOL_EXTRUDE_MIN) {
		_sculpt_extrude_cancel();
		return;
	}
	mesh_object_t *o    = _extrude_object;
	mesh_data_t   *prev = _extrude_prev_data;
	_sculpt_extrude_free();
	_sculpt_finish_edit(o, prev, tr("Extrude"), true);
}

static void _sculpt_extrude_begin(sculpt_face_t *face) {
	mesh_object_t *o = face->object;
	if (o == NULL || o->data == NULL) {
		return;
	}
	_sculpt_cache_ensure();
	sculpt_tool_cache_entry_t *ce = &_sculpt_cache[face->obj_index];
	if (ce->data != o->data || ce->pos == NULL) {
		return;
	}
	ops_mesh_unshare_data(o);
	nodes_mesh_remove(o);

	mesh_data_t *prev_data = o->data;
	i16_array_t *va1_old   = prev_data->vertex_arrays->buffer[1]->values;
	i16_array_t *va2_old   = prev_data->vertex_arrays->buffer[2]->values;
	i16_array_t *va0_old   = prev_data->vertex_arrays->buffer[0]->values;
	u32_array_t *inda      = prev_data->index_array;
	i32          nv        = ce->nv;
	i32          nt        = inda->length / 3;
	i32          K         = face->loop_count;
	f32          scale_pos = prev_data->scale_pos;

	// Compute face normal and center in unpacked local space
	vec4_t local_pts[4];
	vec4_t center = {0.0f, 0.0f, 0.0f, 1.0f};
	for (i32 i = 0; i < K; ++i) {
		i32 c        = face->corners[i];
		local_pts[i] = (vec4_t){ce->pos[c * 3] * scale_pos, ce->pos[c * 3 + 1] * scale_pos, ce->pos[c * 3 + 2] * scale_pos, 1.0f};
		center.x += local_pts[i].x;
		center.y += local_pts[i].y;
		center.z += local_pts[i].z;
	}
	center.x /= (f32)K;
	center.y /= (f32)K;
	center.z /= (f32)K;

	vec4_t n_local = vec4_cross(vec4_sub(local_pts[1], local_pts[0]), vec4_sub(local_pts[2], local_pts[0]));
	if (K == 4) {
		vec4_t n2 = vec4_cross(vec4_sub(local_pts[2], local_pts[0]), vec4_sub(local_pts[3], local_pts[0]));
		n_local   = vec4_add(n_local, n2);
	}
	n_local.w = 0.0f;
	if (vec4_len(n_local) < 1e-8f) {
		return;
	}
	n_local = vec4_norm(n_local);

	mat4_t wmat  = o->base->transform->world;
	mat4_t inv_w = mat4_inv(wmat);
	mat4_t nmat  = mat4_transpose3(inv_w);
	vec4_t n_w   = vec4_apply_mat4(n_local, nmat);
	n_w.w        = 0.0f;
	if (vec4_len(n_w) < 1e-8f) {
		return;
	}
	n_w = vec4_norm(n_w);
	if (_sculpt_mat3_det(wmat) < 0.0f) {
		n_w = vec4_mult(n_w, -1.0f);
	}

	// Local displacement corresponding to 1 world unit along n_w
	vec4_t step_local = vec4_apply_mat4((vec4_t){n_w.x, n_w.y, n_w.z, 0.0f}, inv_w);
	step_local.w      = 0.0f;

	// Build extruded topology: original verts + K cap verts + 4*K side wall verts
	i32 total_v  = nv + K + 4 * K;
	i32 cap_tris = K == 4 ? 2 : 1;
	i32 total_i  = (nt - face->tri_count + cap_tris + 2 * K) * 3;

	f32 *pos = malloc((size_t)total_v * 3 * sizeof(f32));
	f32 *uv  = malloc((size_t)total_v * 2 * sizeof(f32));
	u32 *ind = malloc((size_t)total_i * sizeof(u32));

	for (i32 i = 0; i < nv; ++i) {
		pos[i * 3]     = ce->pos[i * 3] * scale_pos;
		pos[i * 3 + 1] = ce->pos[i * 3 + 1] * scale_pos;
		pos[i * 3 + 2] = ce->pos[i * 3 + 2] * scale_pos;
		uv[i * 2]      = va2_old->buffer[i * 2] / 32767.0f;
		uv[i * 2 + 1]  = va2_old->buffer[i * 2 + 1] / 32767.0f;
	}

	i32 cap_start = nv;
	for (i32 i = 0; i < K; ++i) {
		i32 c           = face->corners[i];
		i32 vi          = cap_start + i;
		pos[vi * 3]     = local_pts[i].x;
		pos[vi * 3 + 1] = local_pts[i].y;
		pos[vi * 3 + 2] = local_pts[i].z;
		uv[vi * 2]      = va2_old->buffer[c * 2] / 32767.0f;
		uv[vi * 2 + 1]  = va2_old->buffer[c * 2 + 1] / 32767.0f;
	}

	i32 side_start = nv + K;
	for (i32 e = 0; e < K; ++e) {
		i32 en = (e + 1) % K;
		i32 s0 = side_start + e * 4;
		// Bottom-0, Bottom-1, Top-1, Top-0
		pos[s0 * 3]     = local_pts[e].x;
		pos[s0 * 3 + 1] = local_pts[e].y;
		pos[s0 * 3 + 2] = local_pts[e].z;
		uv[s0 * 2]      = 0.0f;
		uv[s0 * 2 + 1]  = 0.0f;

		pos[(s0 + 1) * 3]     = local_pts[en].x;
		pos[(s0 + 1) * 3 + 1] = local_pts[en].y;
		pos[(s0 + 1) * 3 + 2] = local_pts[en].z;
		uv[(s0 + 1) * 2]      = 1.0f;
		uv[(s0 + 1) * 2 + 1]  = 0.0f;

		pos[(s0 + 2) * 3]     = local_pts[en].x;
		pos[(s0 + 2) * 3 + 1] = local_pts[en].y;
		pos[(s0 + 2) * 3 + 2] = local_pts[en].z;
		uv[(s0 + 2) * 2]      = 1.0f;
		uv[(s0 + 2) * 2 + 1]  = 1.0f;

		pos[(s0 + 3) * 3]     = local_pts[e].x;
		pos[(s0 + 3) * 3 + 1] = local_pts[e].y;
		pos[(s0 + 3) * 3 + 2] = local_pts[e].z;
		uv[(s0 + 3) * 2]      = 0.0f;
		uv[(s0 + 3) * 2 + 1]  = 1.0f;
	}

	i32 ic = 0;
	for (i32 t = 0; t < nt; ++t) {
		if (t == face->tris[0] || (face->tri_count == 2 && t == face->tris[1])) {
			continue;
		}
		ind[ic++] = inda->buffer[t * 3];
		ind[ic++] = inda->buffer[t * 3 + 1];
		ind[ic++] = inda->buffer[t * 3 + 2];
	}

	// Cap face
	ind[ic++] = cap_start;
	ind[ic++] = cap_start + 1;
	ind[ic++] = cap_start + 2;
	if (K == 4) {
		ind[ic++] = cap_start;
		ind[ic++] = cap_start + 2;
		ind[ic++] = cap_start + 3;
	}

	// Side walls (CCW outward for positive extrude, inward for negative recess)
	for (i32 e = 0; e < K; ++e) {
		i32 s0    = side_start + e * 4;
		ind[ic++] = s0;
		ind[ic++] = s0 + 1;
		ind[ic++] = s0 + 2;
		ind[ic++] = s0;
		ind[ic++] = s0 + 2;
		ind[ic++] = s0 + 3;
	}

	mesh_data_t *live_data = _sculpt_build_mesh_data(o->base->name, pos, uv, total_v, ind, ic, NULL);
	free(uv);
	free(ind);

	// Copy existing normals for untouched verts and face normal for cap verts
	i16_array_t *va0 = live_data->vertex_arrays->buffer[0]->values;
	i16_array_t *va1 = live_data->vertex_arrays->buffer[1]->values;
	for (i32 i = 0; i < nv; ++i) {
		va1->buffer[i * 2]     = va1_old->buffer[i * 2];
		va1->buffer[i * 2 + 1] = va1_old->buffer[i * 2 + 1];
		va0->buffer[i * 4 + 3] = va0_old->buffer[i * 4 + 3];
	}
	for (i32 i = 0; i < K; ++i) {
		i32 vi                  = cap_start + i;
		va1->buffer[vi * 2]     = _sculpt_pack_i16(n_local.x);
		va1->buffer[vi * 2 + 1] = _sculpt_pack_i16(n_local.y);
		va0->buffer[vi * 4 + 3] = _sculpt_pack_i16(n_local.z);
	}
	mesh_data_build_vertices(live_data->_->vertex_buffer, live_data->vertex_arrays);

	_extrude_active       = true;
	_extrude_object       = o;
	_extrude_prev_data    = prev_data;
	_extrude_base_pos     = pos;
	_extrude_vcount       = total_v;
	_extrude_loop_count   = K;
	_extrude_cap_start    = cap_start;
	_extrude_side_start   = side_start;
	_extrude_origin       = vec4_apply_mat4(center, wmat);
	_extrude_world_normal = n_w;
	_extrude_local_step   = step_local;
	_extrude_start_my     = mouse_view_y();
	_extrude_dist         = 0.0f;
	_extrude_t0           = _sculpt_extrude_ray_t();

	mesh_object_set_data(o, live_data);
	_sculpt_extrude_apply_dist(0.0f);
}

// Update, Input, Render

bool ops_sculpt_tool_takes_press() {
	if (!ops_tool_is_sculpt_tool(g_context->tool) || !ops_tool_input_enabled()) {
		return false;
	}
	if (_extrude_active) {
		return true;
	}
	sculpt_face_t face;
	return _sculpt_pick_face(&face);
}

void ops_sculpt_tool_update() {
	if (!ops_tool_is_sculpt_tool(g_context->tool)) {
		if (_extrude_active) {
			_sculpt_extrude_cancel();
		}
		_sculpt_hover_valid = false;
		return;
	}

	if (_extrude_active) {
		if (keyboard_started("escape") || mouse_started("right") || g_context->tool != TOOL_TYPE_EXTRUDE) {
			_sculpt_extrude_cancel();
			return;
		}
		if (mouse_down("left")) {
			f32 dist = _sculpt_extrude_ray_t() - _extrude_t0;
			_sculpt_extrude_apply_dist(dist);
		}
		else {
			_sculpt_extrude_commit();
		}
		return;
	}

	if (!ops_tool_input_enabled()) {
		_sculpt_hover_valid = false;
		return;
	}

	_sculpt_hover_valid = _sculpt_pick_face(&_sculpt_hover);

	if (_sculpt_hover_valid && mouse_started("left")) {
		if (g_context->tool == TOOL_TYPE_SUBDIVIDE) {
			_sculpt_do_subdivide(&_sculpt_hover);
			_sculpt_hover_valid = _sculpt_pick_face(&_sculpt_hover);
		}
		else if (g_context->tool == TOOL_TYPE_EXTRUDE) {
			_sculpt_extrude_begin(&_sculpt_hover);
		}
	}
}

void ops_sculpt_tool_render() {
	if (!ops_tool_is_sculpt_tool(g_context->tool)) {
		return;
	}

	if (_extrude_active) {
		draw_scissor(base_x(), base_y(), base_w(), base_h());
		draw_set_color(0xffffffff);
		i32 K = _extrude_loop_count;
		for (i32 i = 0; i < K; ++i) {
			i32 j = (i + 1) % K;
			ops_tool_draw_line(_extrude_cap_world[i], _extrude_cap_world[j]);
			ops_tool_draw_line(_extrude_base_world[i], _extrude_cap_world[i]);
			ops_tool_draw_line(_extrude_base_world[i], _extrude_base_world[j]);
		}
		draw_flush();
		gpu_disable_scissor();
		return;
	}

	if (!_sculpt_hover_valid) {
		return;
	}

	draw_scissor(base_x(), base_y(), base_w(), base_h());
	draw_set_color(0xffffffff);
	for (i32 i = 0; i < _sculpt_hover.loop_count; ++i) {
		ops_tool_draw_line(_sculpt_hover.world_pts[i], _sculpt_hover.world_pts[(i + 1) % _sculpt_hover.loop_count]);
	}
	draw_flush();
	gpu_disable_scissor();
}
