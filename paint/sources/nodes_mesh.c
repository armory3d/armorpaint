
#include "global.h"

#define NODES_MESH_SOCKET_COL 0xff00d6a3
#define NODES_MESH_MAX_DEPTH  64

static bool nodes_mesh_refresh_pending = false;

static mesh_geo_t *nodes_mesh_eval_node(ui_node_t *node);

// Node definitions

static ui_node_socket_t *nodes_mesh_socket(char *name, char *type, f32_array_t *value, f32 min, f32 max, f32 precision) {
	bool is_mesh = string_equals(type, "MESH");
	return ALLOC_INIT(ui_node_socket_t, {.name          = name,
	                                     .type          = type,
	                                     .color         = is_mesh ? NODES_MESH_SOCKET_COL : nodes_material_get_socket_color(type),
	                                     .default_value = value,
	                                     .min           = min,
	                                     .max           = max,
	                                     .precision     = precision,
	                                     .display       = string_equals(type, "VECTOR") ? 1 : 0});
}

ui_node_t *nodes_mesh_def(ui_node_t_array_t *category, char *name, char *type, u32 color, char *output_type) {
	ui_node_t *n =
	    ALLOC_INIT(ui_node_t,
		           {.name = name, .type = type, .color = color, .inputs = any_array_create(0), .outputs = any_array_create(0), .buttons = any_array_create(0)});
	if (output_type != NULL) {
		char        *output_name = string_equals(output_type, "MESH") ? _tr("Mesh") : string_equals(output_type, "VECTOR") ? _tr("Vector") : _tr("Value");
		f32_array_t *value       = string_equals(output_type, "VECTOR") ? f32_array_create_xyz(0.0, 0.0, 0.0) : f32_array_create_x(0.0);
		any_array_push(n->outputs, nodes_mesh_socket(output_name, output_type, value, 0.0, 1.0, 100));
		n->outputs->buffer[0]->display = 0;
	}
	if (category != NULL) {
		any_array_push(category, n);
	}
	return n;
}

void nodes_mesh_def_mesh(ui_node_t *n) {
	any_array_push(n->inputs, nodes_mesh_socket(_tr("Mesh"), "MESH", f32_array_create_x(0.0), 0.0, 1.0, 100));
}

void nodes_mesh_def_value(ui_node_t *n, char *name, f32 value, f32 min, f32 max, f32 precision) {
	any_array_push(n->inputs, nodes_mesh_socket(name, "VALUE", f32_array_create_x(value), min, max, precision));
}

void nodes_mesh_def_vector(ui_node_t *n, char *name, f32 x, f32 y, f32 z, f32 min, f32 max) {
	any_array_push(n->inputs, nodes_mesh_socket(name, "VECTOR", f32_array_create_xyz(x, y, z), min, max, 100));
}

void nodes_mesh_def_button(ui_node_t *n, char *name, char *type, f32 value, char *texts) {
	ui_node_button_t *b = ALLOC_INIT(ui_node_button_t, {.name          = name,
	                                                    .type          = type,
	                                                    .output        = 0,
	                                                    .default_value = f32_array_create_x(value),
	                                                    .data          = texts != NULL ? u8_array_create_from_string(texts) : NULL,
	                                                    .min           = 0.0,
	                                                    .max           = 1.0,
	                                                    .precision     = 100,
	                                                    .height        = 0});
	any_array_push(n->buttons, b);
}

void nodes_mesh_init() {
	if (nodes_mesh_list != NULL) {
		return;
	}

	nodes_mesh_node_evals   = any_map_create();
	nodes_mesh_node_vectors = any_map_create();

	nodes_mesh_input = any_array_create(0);
	mesh_input_node_init();
	mesh_shape_node_init();
	mesh_object_node_init();
	mesh_image_node_init();
	mesh_layer_mask_node_init();

	nodes_mesh_modifier = any_array_create(0);
	mesh_transform_node_init();
	mesh_array_node_init();
	mesh_scatter_node_init();
	mesh_mirror_node_init();
	mesh_subdivide_node_init();
	mesh_smooth_node_init();
	mesh_decimate_node_init();
	mesh_bevel_node_init();
	mesh_displace_node_init();
	mesh_fluid_node_init();
	mesh_cloth_node_init();
	mesh_fracture_node_init();
	mesh_smoke_node_init();
	mesh_fire_node_init();
	mesh_script_node_init();

	nodes_mesh_combine = any_array_create(0);
	mesh_join_node_init();
	mesh_boolean_node_init();

	nodes_mesh_utilities = any_array_create(0);
	mesh_value_node_init();
	mesh_math_node_init();
	mesh_vector_node_init();

	nodes_mesh_group = any_array_create(0);
	mesh_group_node_init();

	mesh_output_node_init();

	nodes_mesh_categories = any_array_create_from_raw(
	    (void *[]){
	        _tr("Input"),
	        _tr("Modifier"),
	        _tr("Combine"),
	        _tr("Utilities"),
	        _tr("Group"),
	    },
	    5);

	nodes_mesh_list = any_array_create_from_raw(
	    (void *[]){
	        nodes_mesh_input,
	        nodes_mesh_modifier,
	        nodes_mesh_combine,
	        nodes_mesh_utilities,
	        nodes_mesh_group,
	    },
	    5);
}

// Geometry

mesh_geo_t *util_geo_create(i32 vertex_count, i32 index_count) {
	mesh_geo_t *g      = calloc(1, sizeof(mesh_geo_t));
	g->vertex_count    = vertex_count;
	g->index_count     = index_count;
	g->vertex_capacity = vertex_count;
	g->index_capacity  = index_count;
	g->pos             = calloc(vertex_count * 3 + 1, sizeof(f32));
	g->nor             = calloc(vertex_count * 3 + 1, sizeof(f32));
	g->tex             = calloc(vertex_count * 2 + 1, sizeof(f32));
	g->ind             = calloc(index_count + 1, sizeof(u32));
	return g;
}

void util_geo_free(mesh_geo_t *g) {
	free(g->pos);
	free(g->nor);
	free(g->tex);
	free(g->ind);
	free(g);
}

// Uvs box projected over a box which holds all of the mesh, so the uvs stay in 0 - 1
void util_geo_uv_box(mesh_geo_t *g, f32 *mn, f32 *mx) {
	f32 size       = fmaxf(fmaxf(fmaxf(mx[0] - mn[0], mx[1] - mn[1]), mx[2] - mn[2]), 1e-6f); // Same scale on all axes
	f32 gap        = 1.0f / 256.0f;                                                           // Around each cell
	f32 cell       = 0.5f - gap * 2.0f;
	i32 keep[3][2] = {{1, 2}, {0, 2}, {0, 1}};                   // Position axes on the plane of each axis
	f32 at[3][2]   = {{0.5f, 0.0f}, {0.0f, 0.5f}, {0.0f, 0.0f}}; // Corner of the cell of each plane

	// A vertex for each plane its faces are on
	i32 *split = malloc(sizeof(i32) * g->vertex_count * 3);
	i32 *src   = malloc(sizeof(i32) * g->vertex_count * 3);
	u8  *plane = malloc(g->vertex_count * 3);
	for (i32 i = 0; i < g->vertex_count * 3; ++i) {
		split[i] = -1;
	}
	i32 count = 0;
	for (i32 t = 0; t + 2 < g->index_count; t += 3) {
		f32 *a    = &g->pos[g->ind[t] * 3];
		f32 *b    = &g->pos[g->ind[t + 1] * 3];
		f32 *c    = &g->pos[g->ind[t + 2] * 3];
		f32  e[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
		f32  f[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
		f32  n[3] = {fabsf(e[1] * f[2] - e[2] * f[1]), fabsf(e[2] * f[0] - e[0] * f[2]), fabsf(e[0] * f[1] - e[1] * f[0])};
		u8   axis = n[0] > n[1] && n[0] > n[2] ? 0 : n[1] > n[2] ? 1 : 2;
		for (i32 k = 0; k < 3; ++k) {
			i32 key = g->ind[t + k] * 3 + axis;
			if (split[key] < 0) {
				split[key]   = count;
				src[count]   = g->ind[t + k];
				plane[count] = axis;
				count++;
			}
			g->ind[t + k] = split[key];
		}
	}

	f32 *pos = malloc(sizeof(f32) * (count * 3 + 1));
	f32 *nor = malloc(sizeof(f32) * (count * 3 + 1));
	f32 *tex = malloc(sizeof(f32) * (count * 2 + 1));
	for (i32 i = 0; i < count; ++i) {
		memcpy(&pos[i * 3], &g->pos[src[i] * 3], sizeof(f32) * 3);
		memcpy(&nor[i * 3], &g->nor[src[i] * 3], sizeof(f32) * 3);
		u8 p = plane[i];
		for (i32 k = 0; k < 2; ++k) { // A surface may reach a little past the box, stay in the cell
			i32 axis       = keep[p][k];
			f32 x          = fminf(fmaxf((pos[i * 3 + axis] - mn[axis]) / size, 0.0f), 1.0f);
			tex[i * 2 + k] = at[p][k] + gap + x * cell;
		}
	}
	free(split);
	free(src);
	free(plane);
	free(g->pos);
	free(g->nor);
	free(g->tex);
	g->pos             = pos;
	g->nor             = nor;
	g->tex             = tex;
	g->vertex_count    = count;
	g->vertex_capacity = count;
}

mesh_geo_t *nodes_mesh_geo_from_data(mesh_data_t *md) {
	i16_array_t *va0 = md->vertex_arrays->buffer[0]->values;
	i16_array_t *va1 = md->vertex_arrays->buffer[1]->values;
	i16_array_t *va2 = md->vertex_arrays->length > 2 ? md->vertex_arrays->buffer[2]->values : NULL;
	mesh_geo_t  *g   = util_geo_create(va0->length / 4, md->index_array->length);
	f32          sp  = md->scale_pos / 32767.0;
	f32          st  = md->scale_tex / 32767.0;
	for (i32 i = 0; i < g->vertex_count; ++i) {
		g->pos[i * 3]     = va0->buffer[i * 4] * sp;
		g->pos[i * 3 + 1] = va0->buffer[i * 4 + 1] * sp;
		g->pos[i * 3 + 2] = va0->buffer[i * 4 + 2] * sp;
		g->nor[i * 3]     = va1->buffer[i * 2] / 32767.0;
		g->nor[i * 3 + 1] = va1->buffer[i * 2 + 1] / 32767.0;
		g->nor[i * 3 + 2] = va0->buffer[i * 4 + 3] / 32767.0;
		if (va2 != NULL) {
			g->tex[i * 2]     = va2->buffer[i * 2] * st;
			g->tex[i * 2 + 1] = va2->buffer[i * 2 + 1] * st;
		}
	}
	memcpy(g->ind, md->index_array->buffer, g->index_count * sizeof(u32));
	return g;
}

static i16 nodes_mesh_pack(f32 f) {
	f     = f < -1.0f ? -1.0f : (f > 1.0f ? 1.0f : f);
	f32 x = f * 32767.0;
	i32 t = (i32)x;
	f32 r = x - (f32)t;
	return (i16)(t + (r >= 0.5f) - (r <= -0.5f));
}

mesh_data_t *nodes_mesh_geo_to_data(mesh_geo_t *g, char *name) {
	f32 scale_pos = 0.0;
	f32 scale_tex = 1.0;
	for (i32 i = 0; i < g->vertex_count; ++i) {
		scale_pos = math_max(scale_pos, math_abs(g->pos[i * 3]));
		scale_pos = math_max(scale_pos, math_abs(g->pos[i * 3 + 1]));
		scale_pos = math_max(scale_pos, math_abs(g->pos[i * 3 + 2]));
		scale_tex = math_max(scale_tex, math_abs(g->tex[i * 2]));
		scale_tex = math_max(scale_tex, math_abs(g->tex[i * 2 + 1]));
	}
	if (scale_pos <= 0.0) {
		scale_pos = 1.0;
	}

	i16_array_t *va0  = i16_array_create(g->vertex_count * 4);
	i16_array_t *va1  = i16_array_create(g->vertex_count * 2);
	i16_array_t *va2  = i16_array_create(g->vertex_count * 2);
	u32_array_t *inda = u32_array_create(g->index_count);
	for (i32 i = 0; i < g->vertex_count; ++i) {
		va0->buffer[i * 4]     = nodes_mesh_pack(g->pos[i * 3] / scale_pos);
		va0->buffer[i * 4 + 1] = nodes_mesh_pack(g->pos[i * 3 + 1] / scale_pos);
		va0->buffer[i * 4 + 2] = nodes_mesh_pack(g->pos[i * 3 + 2] / scale_pos);
		va0->buffer[i * 4 + 3] = nodes_mesh_pack(g->nor[i * 3 + 2]);
		va1->buffer[i * 2]     = nodes_mesh_pack(g->nor[i * 3]);
		va1->buffer[i * 2 + 1] = nodes_mesh_pack(g->nor[i * 3 + 1]);
		va2->buffer[i * 2]     = nodes_mesh_pack(g->tex[i * 2] / scale_tex);
		va2->buffer[i * 2 + 1] = nodes_mesh_pack(g->tex[i * 2 + 1] / scale_tex);
	}
	memcpy(inda->buffer, g->ind, g->index_count * sizeof(u32));

	mesh_data_t *raw   = ALLOC_INIT(mesh_data_t, {.name          = string_copy(name),
	                                              .vertex_arrays = any_array_create_from_raw(
	                                                  (void *[]){
	                                                      ALLOC_INIT(vertex_array_t, {.values = va0, .attrib = "pos", .data = "short4norm"}),
	                                                      ALLOC_INIT(vertex_array_t, {.values = va1, .attrib = "nor", .data = "short2norm"}),
	                                                      ALLOC_INIT(vertex_array_t, {.values = va2, .attrib = "tex", .data = "short2norm"}),
	                                                  },
	                                                  3),
	                                              .index_array = inda,
	                                              .scale_pos   = scale_pos,
	                                              .scale_tex   = scale_tex});
	mesh_data_t *md    = mesh_data_create(raw);
	md->_->owns_arrays = true;
	return md;
}

void nodes_mesh_geo_flip(mesh_geo_t *g) {
	for (i32 i = 0; i + 2 < g->index_count; i += 3) {
		u32 t         = g->ind[i + 1];
		g->ind[i + 1] = g->ind[i + 2];
		g->ind[i + 2] = t;
	}
}

void nodes_mesh_geo_copy_into(mesh_geo_t *dst, mesh_geo_t *src, i32 vertex_offset, i32 index_offset) {
	memcpy(dst->pos + vertex_offset * 3, src->pos, src->vertex_count * 3 * sizeof(f32));
	memcpy(dst->nor + vertex_offset * 3, src->nor, src->vertex_count * 3 * sizeof(f32));
	memcpy(dst->tex + vertex_offset * 2, src->tex, src->vertex_count * 2 * sizeof(f32));
	for (i32 i = 0; i < src->index_count; ++i) {
		dst->ind[index_offset + i] = src->ind[i] + vertex_offset;
	}
}

void nodes_mesh_geo_transform(mesh_geo_t *g, mat4_t m) {
	mat4_t nm = mat4_transpose3(mat4_inv(m));
	for (i32 i = 0; i < g->vertex_count; ++i) {
		vec4_t p          = vec4_apply_mat4((vec4_t){g->pos[i * 3], g->pos[i * 3 + 1], g->pos[i * 3 + 2], 1.0}, m);
		vec4_t n          = vec4_norm(vec4_apply_mat4((vec4_t){g->nor[i * 3], g->nor[i * 3 + 1], g->nor[i * 3 + 2], 0.0}, nm));
		g->pos[i * 3]     = p.x;
		g->pos[i * 3 + 1] = p.y;
		g->pos[i * 3 + 2] = p.z;
		g->nor[i * 3]     = n.x;
		g->nor[i * 3 + 1] = n.y;
		g->nor[i * 3 + 2] = n.z;
	}
	if (mat4_determinant(m) < 0.0) {
		nodes_mesh_geo_flip(g);
	}
}

static i32 nodes_mesh_sort_f32(const void *a, const void *b) {
	f32 x = *(f32 *)a, y = *(f32 *)b;
	return (x > y) - (x < y);
}

// Surface crossings of a ray up from (x, y), sorted
static i32 nodes_mesh_column_hits(f32 *pos, u32 *ind, i32 index_count, f32 x, f32 y, f32 *hits) {
	i32 count = 0;
	for (i32 t = 0; t + 2 < index_count; t += 3) {
		f32 *a = &pos[ind[t] * 3];
		f32 *b = &pos[ind[t + 1] * 3];
		f32 *c = &pos[ind[t + 2] * 3];
		f32  d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
		if (fabsf(d) < 1e-12f) {
			continue; // Parallel to the ray
		}
		f32 u = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
		f32 v = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
		f32 w = 1.0f - u - v;
		if (u < 0.0f || v < 0.0f || w < 0.0f) {
			continue;
		}
		hits[count++] = u * a[2] + v * b[2] + w * c[2];
	}
	qsort(hits, count, sizeof(f32), nodes_mesh_sort_f32);
	return count;
}

// Marks the lattice points origin + index * cell which are inside the closed mesh, by casting a ray up each column
void nodes_mesh_geo_voxelize(f32 *pos, u32 *ind, i32 index_count, f32 *origin, f32 cell, i32 nx, i32 ny, i32 nz, u8 *inside) {
	f32 *hits = malloc(sizeof(f32) * (index_count / 3 + 1));
	for (i32 j = 0; j < ny; ++j) {
		for (i32 i = 0; i < nx; ++i) {
			f32 x     = origin[0] + i * cell;
			f32 y     = origin[1] + j * cell;
			i32 count = nodes_mesh_column_hits(pos, ind, index_count, x, y, hits);
			if (count % 2 == 1) {
				// The ray went through an edge and counted it twice or not at all, try again beside it
				count = nodes_mesh_column_hits(pos, ind, index_count, x + cell * 0.0137f, y + cell * 0.0071f, hits);
				if (count % 2 == 1) {
					count = 0;
				}
			}
			// Points between pairs of surface crossings are inside
			i32 h = 0;
			for (i32 k = 0; k < nz; ++k) {
				f32 z = origin[2] + k * cell;
				while (h < count && hits[h] < z) {
					h++;
				}
				inside[i + nx * (j + ny * k)] = h % 2;
			}
		}
	}
	free(hits);
}

// Evaluation

ui_node_link_t *nodes_mesh_link(ui_node_canvas_t *c, ui_node_t *node, i32 socket) {
	for (i32 i = 0; i < c->links->length; ++i) {
		ui_node_link_t *l = c->links->buffer[i];
		if (l->to_id == node->id && l->to_socket == socket) {
			return l;
		}
	}
	return NULL;
}

ui_node_t *nodes_mesh_linked_node(ui_node_canvas_t *c, ui_node_t *node, i32 socket) {
	ui_node_link_t *l = nodes_mesh_link(c, node, socket);
	return l != NULL ? ui_get_node(c->nodes, l->from_id) : NULL;
}

// Socket value, taken from the linked value, math or vector node when there is one
vec4_t nodes_mesh_vector(ui_node_t *node, i32 socket) {
	ui_node_socket_t *s      = node->inputs->buffer[socket];
	f32              *v      = s->default_value->buffer;
	vec4_t            result = s->default_value->length > 2 ? (vec4_t){v[0], v[1], v[2], 1.0} : (vec4_t){v[0], v[0], v[0], 1.0};
	ui_node_link_t   *link   = nodes_mesh_link(nodes_mesh_eval_canvas, node, socket);
	ui_node_t        *from   = link != NULL ? ui_get_node(nodes_mesh_eval_canvas->nodes, link->from_id) : NULL;
	if (from == NULL || nodes_mesh_eval_depth >= NODES_MESH_MAX_DEPTH) {
		return result;
	}
	vec4_t (*node_vector)(ui_node_t *) = any_map_get(nodes_mesh_node_vectors, from->type);
	if (node_vector != NULL) {
		nodes_mesh_vector_socket = link->from_socket;
		nodes_mesh_eval_depth++;
		result = node_vector(from);
		nodes_mesh_eval_depth--;
	}
	return result;
}

f32 nodes_mesh_value(ui_node_t *node, i32 socket) {
	return nodes_mesh_vector(node, socket).x;
}

i32 nodes_mesh_button(ui_node_t *node, i32 button) {
	return (i32)node->buttons->buffer[button]->default_value->buffer[0];
}

static ui_node_t_array_t *nodes_mesh_all_nodes(ui_node_canvas_t *c) {
	ui_node_t_array_t *nodes    = any_array_create(0);
	any_array_t       *canvases = any_array_create(0);
	any_array_push(canvases, c);
	for (i32 k = 0; k < canvases->length; ++k) {
		ui_node_canvas_t *cc = canvases->buffer[k];
		for (i32 i = 0; i < cc->nodes->length; ++i) {
			ui_node_t *n = cc->nodes->buffer[i];
			any_array_push(nodes, n);
			if (string_equals(n->type, "GROUP")) {
				node_group_t *g = nodes_mesh_get_group(n->name);
				if (g != NULL && array_index_of(canvases, g->canvas) == -1) {
					any_array_push(canvases, g->canvas);
				}
			}
		}
	}
	array_delete(canvases);
	return nodes;
}

static bool nodes_mesh_has_node(ui_node_canvas_t *c, char *type) {
	ui_node_t_array_t *nodes = nodes_mesh_all_nodes(c);
	bool               found = false;
	for (i32 i = 0; i < nodes->length && !found; ++i) {
		found = string_equals(nodes->buffer[i]->type, type);
	}
	array_delete(nodes);
	return found;
}

// Sand from the fluid node, rendered as individual grains by the full path tracer
bool nodes_mesh_is_granular(mesh_object_t *o) {
	mesh_nodes_t *slot = nodes_mesh_get(o, false);
	if (slot == NULL || slot->canvas == NULL) {
		return false;
	}
	ui_node_t_array_t *nodes = nodes_mesh_all_nodes(slot->canvas);
	bool               found = false;
	for (i32 i = 0; i < nodes->length && !found; ++i) {
		ui_node_t *n = nodes->buffer[i];
		found        = string_equals(n->type, "MESH_FLUID") && nodes_mesh_button(n, 0) == 2;
	}
	array_delete(nodes);
	return found;
}

// Gas from the smoke and fire nodes, rendered as a volume by the full path tracer
bool nodes_mesh_is_volume(mesh_object_t *o) {
	mesh_nodes_t *slot = nodes_mesh_get(o, false);
	return slot != NULL && slot->canvas != NULL && (nodes_mesh_has_node(slot->canvas, "MESH_SMOKE") || nodes_mesh_has_node(slot->canvas, "MESH_FIRE"));
}

static mesh_nodes_t *nodes_mesh_find(i32 uid) {
	for (i32 i = 0; nodes_mesh_slots != NULL && i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t *s = nodes_mesh_slots->buffer[i];
		if (s->uid == uid) {
			return s;
		}
	}
	return NULL;
}

mesh_object_t *nodes_mesh_node_object(ui_node_t *n) {
	f32_array_t *v = n->buttons->buffer[0]->default_value;
	return v->length > 2 && v->buffer[1] >= 0 ? nodes_mesh_object((i32)v->buffer[1]) : NULL;
}

// Scene mesh nodes follow their object when meshes are reordered
static void nodes_mesh_sync_objects(ui_node_canvas_t *c) {
	mesh_object_t_array_t *objects = g_project->_->paint_objects;
	for (i32 i = 0; i < c->nodes->length; ++i) {
		ui_node_t *n = c->nodes->buffer[i];
		if (!string_equals(n->type, "MESH_OBJECT") && !string_equals(n->type, "MESH_SCATTER")) {
			continue;
		}
		ui_node_button_t *b = n->buttons->buffer[0];
		if (b->default_value->length < 3) {
			b->default_value = f32_array_create_xyz(b->default_value->buffer[0], -1, b->default_value->buffer[0]);
		}
		f32 *v     = b->default_value->buffer;
		i32  index = (i32)v[0];
		if (v[1] < 0 || index != (i32)v[2]) {
			// Loaded from a file or picked by the user
			v[1] = index >= 0 && index < objects->length ? objects->buffer[index]->base->uid : -1;
		}
		else {
			mesh_object_t *o = nodes_mesh_object((i32)v[1]);
			if (o != NULL) {
				index = array_index_of(objects, o);
			}
		}
		v[0] = index;
		v[2] = index;
	}
}

// Whether the nodes of an object use the mesh of the target object
static bool nodes_mesh_reaches(mesh_object_t *o, i32 target_uid, i32 depth) {
	if (o->base->uid == target_uid) {
		return true;
	}
	mesh_nodes_t *slot = nodes_mesh_find(o->base->uid);
	if (slot == NULL || depth > NODES_MESH_MAX_DEPTH) {
		return false;
	}
	ui_node_t_array_t *nodes = nodes_mesh_all_nodes(slot->canvas);
	for (i32 i = 0; i < nodes->length; ++i) {
		ui_node_t *n = nodes->buffer[i];
		if (!string_equals(n->type, "MESH_OBJECT")) {
			continue;
		}
		mesh_object_t *ref = nodes_mesh_node_object(n);
		if (ref != NULL && nodes_mesh_reaches(ref, target_uid, depth + 1)) {
			array_delete(nodes);
			return true;
		}
	}
	array_delete(nodes);
	return false;
}

// Meshes which depend on each other use the original mesh instead of the output
mesh_data_t *nodes_mesh_object_data(mesh_object_t *self, mesh_object_t *ref) {
	mesh_nodes_t *slot = nodes_mesh_find(ref->base->uid);
	if (slot != NULL && slot->output != slot->input && nodes_mesh_reaches(ref, self->base->uid, 0)) {
		return slot->input;
	}
	return ref->data;
}

mat4_t nodes_mesh_object_matrix(mesh_object_t *self, mesh_object_t *ref) {
	return mat4_mult_mat(ref->base->transform->world, mat4_inv(self->base->transform->world));
}

mesh_geo_t *nodes_mesh_eval_input(ui_node_t *node, i32 socket) {
	ui_node_link_t *link = nodes_mesh_link(nodes_mesh_eval_canvas, node, socket);
	ui_node_t      *from = link != NULL ? ui_get_node(nodes_mesh_eval_canvas->nodes, link->from_id) : NULL;
	if (from == NULL || link->from_socket >= from->outputs->length || !string_equals(from->outputs->buffer[link->from_socket]->type, "MESH")) {
		return util_geo_create(0, 0);
	}
	nodes_mesh_eval_socket = link->from_socket;
	return nodes_mesh_eval_node(from);
}

mesh_geo_t *nodes_mesh_geo_modify(mesh_geo_t *g, char *type, f32 value) {
	mesh_object_t *o = nodes_mesh_eval_object != NULL ? nodes_mesh_eval_object : g_context->paint_object;
	if (g->index_count == 0 || o == NULL) {
		return g;
	}

	mesh_object_t temp = *o;
	temp.data          = nodes_mesh_geo_to_data(g, o->base->name);
	util_geo_free(g);

	// Modifiers swap the data of the object and free the previous one on the next frame
	bool smooth = true;
	if (string_equals(type, "MESH_SUBDIVIDE")) {
		i32 levels = math_floor(value);
		for (i32 i = 0; i < levels && i < 6; ++i) {
			_util_mesh_subdivide(&temp);
		}
	}
	else if (string_equals(type, "MESH_SMOOTH")) {
		i32 iterations = math_floor(value);
		for (i32 i = 0; i < iterations && i < 32; ++i) {
			_util_mesh_smooth(&temp);
		}
	}
	else if (string_equals(type, "MESH_DECIMATE")) {
		if (value < 1.0) {
			_util_mesh_decimate(&temp, math_max(value, 0.01));
			nodes_mesh_eval_unwrap = true;
		}
	}
	else if (string_equals(type, "MESH_BEVEL")) {
		if (value > 0.0) {
			_util_mesh_bevel(&temp, value);
			nodes_mesh_eval_unwrap = true;
		}
	}
	else {
		smooth = value > 0.0; // Normals only
	}
	util_mesh_calc_normals(any_array_create_from_raw_tmp((void *[]){&temp}, 1), smooth);

	g = nodes_mesh_geo_from_data(temp.data);
	util_mesh_delete_data_uncache(temp.data);
	return g;
}

// Subdivide, smooth, decimate and bevel nodes
mesh_geo_t *nodes_mesh_eval_modifier(ui_node_t *node) {
	mesh_geo_t *g = nodes_mesh_eval_input(node, 0);
	if (g->index_count > 0) {
		g = nodes_mesh_geo_modify(g, node->type, nodes_mesh_value(node, 1));
	}
	return g;
}

static mesh_geo_t *nodes_mesh_eval_node(ui_node_t *node) {
	if (++nodes_mesh_eval_depth > NODES_MESH_MAX_DEPTH) {
		return util_geo_create(0, 0); // Links form a loop
	}

	mesh_geo_t *(*node_eval)(ui_node_t *) = any_map_get(nodes_mesh_node_evals, node->type);
	mesh_geo_t *g                         = node_eval != NULL ? node_eval(node) : util_geo_create(0, 0);

	nodes_mesh_eval_depth--;
	return g;
}

// Returns NULL when the original mesh is used as is
static mesh_data_t *nodes_mesh_eval(mesh_nodes_t *slot, mesh_object_t *o) {
	mesh_scatter_clear(o->base->uid);
	ui_node_t *output = NULL;
	for (i32 i = 0; i < slot->canvas->nodes->length; ++i) {
		ui_node_t *n = slot->canvas->nodes->buffer[i];
		if (string_equals(n->type, "MESH_OUTPUT")) {
			output = n;
			break;
		}
	}
	if (output == NULL) {
		return NULL;
	}
	ui_node_t *from = nodes_mesh_linked_node(slot->canvas, output, 0);
	if (from == NULL || from->outputs->length == 0 || string_equals(from->type, "MESH_INPUT")) {
		return NULL;
	}

	nodes_mesh_eval_canvas      = slot->canvas;
	nodes_mesh_eval_slot        = slot;
	nodes_mesh_eval_object      = o;
	nodes_mesh_eval_unwrap      = false;
	nodes_mesh_eval_depth       = 0;
	nodes_mesh_eval_reads_frame = false;
	nodes_mesh_eval_socket      = nodes_mesh_link(slot->canvas, output, 0)->from_socket;
	nodes_mesh_group_reset_eval();
	mesh_geo_t *g          = nodes_mesh_eval_node(from);
	nodes_mesh_eval_object = NULL;
	slot->reads_frame      = nodes_mesh_eval_reads_frame;
	mesh_image_node_clear();

	if (g->index_count == 0) {
		// Keep the vertex buffers valid
		util_geo_free(g);
		g         = util_geo_create(3, 3);
		g->ind[1] = 1;
		g->ind[2] = 2;
		g->nor[2] = g->nor[5] = g->nor[8] = 1.0;
		nodes_mesh_eval_unwrap            = false;
	}

	mesh_data_t *md = nodes_mesh_geo_to_data(g, o->base->name);
	util_geo_free(g);
	return md;
}

u32 nodes_mesh_hash_bytes(u32 hash, void *data, i32 length) {
	for (i32 i = 0; i < length; ++i) {
		hash = (hash ^ ((unsigned char *)data)[i]) * 16777619u;
	}
	return hash;
}

// Covers what changes the result, node positions are left out
static u32 nodes_mesh_hash_canvas(u32 hash, ui_node_canvas_t *c, mesh_object_t *o, i32 depth) {
	for (i32 i = 0; i < c->nodes->length; ++i) {
		ui_node_t *n = c->nodes->buffer[i];
		hash         = nodes_mesh_hash_bytes(hash, &n->id, sizeof(n->id));
		hash         = nodes_mesh_hash_bytes(hash, n->type, string_length(n->type));
		if (string_equals(n->type, "GROUP")) {
			hash            = nodes_mesh_hash_bytes(hash, n->name, string_length(n->name));
			node_group_t *g = nodes_mesh_get_group(n->name);
			if (g != NULL && depth < NODES_MESH_MAX_DEPTH) {
				hash = nodes_mesh_hash_canvas(hash, g->canvas, o, depth + 1);
			}
		}
		if (string_equals(n->type, "MESH_OBJECT")) {
			// Rebuild when the other mesh changes or either of the two moves
			mesh_object_t *ref = nodes_mesh_node_object(n);
			if (ref != NULL) {
				mesh_data_t *data  = nodes_mesh_object_data(o, ref);
				mat4_t       m     = nodes_mesh_object_matrix(o, ref);
				i32          count = data->index_array->length;
				hash               = nodes_mesh_hash_bytes(hash, &data, sizeof(data));
				hash               = nodes_mesh_hash_bytes(hash, &count, sizeof(count));
				hash               = nodes_mesh_hash_bytes(hash, m.m, sizeof(f32) * 16);
			}
			hash = nodes_mesh_hash_bytes(hash, &ref, sizeof(ref));
			continue;
		}
		if (string_equals(n->type, "MESH_SCATTER")) {
			mesh_object_t *ref = nodes_mesh_node_object(n);
			if (ref != NULL) {
				i32 count = ref->data->index_array->length;
				hash      = nodes_mesh_hash_bytes(hash, &ref->data, sizeof(ref->data));
				hash      = nodes_mesh_hash_bytes(hash, &count, sizeof(count));
				hash      = nodes_mesh_hash_bytes(hash, ref->base->transform->world.m, sizeof(f32) * 16);
			}
			hash = nodes_mesh_hash_bytes(hash, &ref, sizeof(ref));
			hash = nodes_mesh_hash_bytes(hash, o->base->transform->world.m, sizeof(f32) * 16);
		}
		if (string_equals(n->type, "TEX_IMAGE") || string_equals(n->type, "LAYER_MASK")) {
			gpu_texture_t *texture = mesh_image_node_texture(n); // Reimported, replaced or swapped by undo
			hash                   = nodes_mesh_hash_bytes(hash, &texture, sizeof(texture));
		}
		if (string_equals(n->type, "MESH_DISPLACE")) {
			gpu_texture_t *texture = mesh_displace_node_texture(n);
			hash                   = nodes_mesh_hash_bytes(hash, &texture, sizeof(texture));
		}
		for (i32 j = 0; j < n->inputs->length; ++j) {
			f32_array_t *v = n->inputs->buffer[j]->default_value;
			if (j > 0 && string_equals(n->type, "MESH_SCRIPT")) {
				char *name = n->inputs->buffer[j]->name; // Scripts read their inputs by name
				hash       = nodes_mesh_hash_bytes(hash, name, string_length(name));
			}
			if (v != NULL) {
				hash = nodes_mesh_hash_bytes(hash, v->buffer, v->length * sizeof(f32));
			}
		}
		for (i32 j = 0; j < n->buttons->length; ++j) {
			f32_array_t *v = n->buttons->buffer[j]->default_value;
			if (v != NULL && v->length > 0) {
				hash = nodes_mesh_hash_bytes(hash, v->buffer, sizeof(f32));
			}
			u8_array_t *data = n->buttons->buffer[j]->data;
			if (data != NULL) {
				hash = nodes_mesh_hash_bytes(hash, data->buffer, data->length);
			}
		}
	}
	for (i32 i = 0; i < c->links->length; ++i) {
		ui_node_link_t *l = c->links->buffer[i];
		hash              = nodes_mesh_hash_bytes(hash, &l->from_id, sizeof(i32) * 4);
	}
	return hash;
}

u32 nodes_mesh_hash(ui_node_canvas_t *c, mesh_object_t *o) {
	return nodes_mesh_hash_canvas(2166136261u, c, o, 0);
}

// Slots

mesh_object_t *nodes_mesh_object(i32 uid) {
	if (g_project->_->paint_objects == NULL) {
		return NULL;
	}
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		if (g_project->_->paint_objects->buffer[i]->base->uid == uid) {
			return g_project->_->paint_objects->buffer[i];
		}
	}
	return NULL;
}

static bool nodes_mesh_is_default(ui_node_canvas_t *c) {
	return c->nodes->length == 2 && c->links->length == 1;
}

static ui_node_canvas_t *nodes_mesh_default_canvas(ui_nodes_t *nodes) {
	nodes_mesh_init();
	ui_node_canvas_t *c  = ALLOC_INIT(ui_node_canvas_t, {.name = "", .nodes = any_array_create(0), .links = any_array_create(0)});
	ui_node_t        *in = ui_nodes_make_node(nodes_mesh_input_def, nodes, c);
	in->x                = 100;
	in->y                = 200;
	any_array_push(c->nodes, in);
	ui_node_t *out = ui_nodes_make_node(nodes_mesh_output_def, nodes, c);
	out->x         = 420;
	out->y         = 200;
	any_array_push(c->nodes, out);
	ui_node_link_t *l = ALLOC_INIT(ui_node_link_t, {.id = 0, .from_id = in->id, .from_socket = 0, .to_id = out->id, .to_socket = 0});
	any_array_push(c->links, l);
	ui_nodes_node_changed = NULL;
	return c;
}

mesh_nodes_t *nodes_mesh_get(mesh_object_t *o, bool create) {
	if (o == NULL) {
		return NULL;
	}
	mesh_nodes_t *slot = NULL;
	if (nodes_mesh_slots != NULL) {
		for (i32 i = 0; i < nodes_mesh_slots->length; ++i) {
			mesh_nodes_t *s = nodes_mesh_slots->buffer[i];
			if (s->uid == o->base->uid) {
				slot = s;
				break;
			}
		}
	}
	if (slot == NULL) {
		if (!create) {
			return NULL;
		}
		if (nodes_mesh_slots == NULL) {
			nodes_mesh_slots = any_array_create(0);
		}
		slot         = ALLOC_INIT(mesh_nodes_t, {.uid = o->base->uid, .input = o->data, .output = o->data});
		slot->nodes  = ui_nodes_create();
		slot->canvas = nodes_mesh_default_canvas(slot->nodes);
		slot->hash   = nodes_mesh_hash(slot->canvas, o);
		any_array_push(nodes_mesh_slots, slot);
	}
	if (slot->output == slot->input) {
		// The original mesh is in use, mesh tab operations may have replaced it
		slot->input  = o->data;
		slot->output = o->data;
	}
	slot->canvas->name = o->base->name;
	nodes_mesh_sync_objects(slot->canvas);
	for (i32 i = 0; g_project->_->mesh_groups != NULL && i < g_project->_->mesh_groups->length; ++i) {
		nodes_mesh_sync_objects(g_project->_->mesh_groups->buffer[i]->canvas);
	}
	return slot;
}

// The original mesh is kept in memory while the object shows the output mesh
bool nodes_mesh_holds(mesh_data_t *data) {
	if (nodes_mesh_slots == NULL) {
		return false;
	}
	for (i32 i = 0; i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t *s = nodes_mesh_slots->buffer[i];
		if (s->input == data && s->output != s->input) {
			return true;
		}
	}
	return false;
}

// Replaces the mesh of an object, the previous one is left to the caller
static void nodes_mesh_set_data(mesh_object_t *o, mesh_data_t *data, bool unwrap) {
	mesh_object_set_data(o, data);
	transform_build_matrix(o->base->transform);
	nodes_mesh_refresh_pending = true; // Meshes using this one

	physics_body_t *body = o->base->_->body;
	if (body != NULL && body->shape == PHYSICS_SHAPE_MESH) {
		physics_body_sync_transform(body); // Mesh collider takes the new triangles
	}

	if (unwrap) {
		util_mesh_uv_unwrap(any_array_create_from_raw_tmp((void *[]){o}, 1));
	}
	else if (g_context->merged_object != NULL || g_project->_->paint_objects->length > 1) {
		util_mesh_merge(NULL);
	}

	char          *uid_key = i32_to_string(o->base->uid);
	gpu_texture_t *preview = tab_meshes_preview_map != NULL ? any_map_get(tab_meshes_preview_map, uid_key) : NULL;
	if (preview != NULL) {
		gpu_delete_texture(preview);
		map_delete(tab_meshes_preview_map, uid_key);
	}

	util_uv_uvmap_cached       = false;
	util_uv_trianglemap_cached = false;
	util_uv_seammap_cached     = false;
	util_uv_dilatemap_cached   = false;
	render_path_raytrace_ready = false;
	g_context->ddirty          = 2;
	ui_dock_redraw(TAB_AREA_SIDEBAR0);
}

void nodes_mesh_update(mesh_object_t *o, bool force) {
	mesh_nodes_t *slot = nodes_mesh_get(o, false);
	if (slot == NULL || nodes_mesh_script_running) {
		return;
	}
	force       = force || slot->dirty || (slot->reads_frame && slot->frame != tab_timeline_selected_frame);
	slot->dirty = false;
	slot->frame = tab_timeline_selected_frame;
	u32 hash    = nodes_mesh_hash(slot->canvas, o);
	if (!force && hash == slot->hash) {
		return;
	}
	slot->hash = hash;

	bool         had_scatter = mesh_scatter_has(o->base->uid);
	mesh_data_t *out         = nodes_mesh_eval(slot, o);
	if (out == NULL) {
		out               = slot->input;
		slot->reads_frame = false;
	}
	mesh_data_t *old = o->data;
	if (out == old) {
		if (had_scatter || mesh_scatter_has(o->base->uid)) {
			render_path_raytrace_ready = false;
			g_context->ddirty          = 2;
		}
		return;
	}

	if (old != slot->input && !util_mesh_data_is_shared(old)) {
		sys_notify_on_next_frame(&util_mesh_delete_data_uncache, old);
	}
	slot->output = out;
	nodes_mesh_set_data(o, out, nodes_mesh_eval_unwrap && out != slot->input);
}

// Drops the nodes of an object, the output mesh stays with the object
void nodes_mesh_remove(mesh_object_t *o) {
	if (nodes_mesh_slots == NULL) {
		return;
	}
	nodes_mesh_refresh_pending = true;
	for (i32 i = 0; i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t *slot = nodes_mesh_slots->buffer[i];
		if (slot->uid != o->base->uid) {
			continue;
		}
		array_splice(nodes_mesh_slots, i, 1);
		mesh_script_node_state_free(slot->uid);
		if (mesh_scatter_has(slot->uid)) {
			mesh_scatter_clear(slot->uid);
			render_path_raytrace_ready = false;
			g_context->ddirty          = 2;
		}
		sim_world_invalidate();
		mesh_data_t *input = slot->output != slot->input ? slot->input : NULL;
		if (input != NULL && util_mesh_data_owner(input) == -1 && !nodes_mesh_holds(input)) {
			sys_notify_on_next_frame(&util_mesh_delete_data_uncache, input);
		}
		return;
	}
}

// Canvases of all objects with nodes, for asset index updates
ui_node_canvas_t_array_t *nodes_mesh_canvases() {
	ui_node_canvas_t_array_t *canvases = any_array_create(0);
	for (i32 i = 0; nodes_mesh_slots != NULL && i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t *slot = nodes_mesh_slots->buffer[i];
		any_array_push(canvases, slot->canvas);
	}
	for (i32 i = 0; g_project->_->mesh_groups != NULL && i < g_project->_->mesh_groups->length; ++i) {
		node_group_t *g = g_project->_->mesh_groups->buffer[i];
		any_array_push(canvases, g->canvas);
	}
	return canvases;
}

bool nodes_mesh_group_in_use(node_group_t *group) {
	ui_node_canvas_t_array_t *canvases = nodes_mesh_canvases();
	bool                      used     = false;
	for (i32 i = 0; i < canvases->length && !used; ++i) {
		ui_node_canvas_t *c = canvases->buffer[i];
		for (i32 j = 0; j < c->nodes->length && !used; ++j) {
			ui_node_t *n = c->nodes->buffer[j];
			used         = string_equals(n->type, "GROUP") && string_equals(n->name, group->canvas->name);
		}
	}
	array_delete(canvases);
	return used;
}

void nodes_mesh_update_all() {
	for (i32 i = 0; nodes_mesh_slots != NULL && i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t  *slot = nodes_mesh_slots->buffer[i];
		mesh_object_t *o    = nodes_mesh_object(slot->uid);
		if (o != NULL) {
			nodes_mesh_update(o, false);
		}
	}
}

bool nodes_mesh_has_nodes(mesh_object_t *o) {
	mesh_nodes_t *slot = nodes_mesh_get(o, false);
	return slot != NULL && !nodes_mesh_is_default(slot->canvas);
}

// The output mesh becomes the original mesh, the next edit starts from a default canvas
void nodes_mesh_apply(mesh_object_t *o) {
	nodes_mesh_remove(o);
	ui_nodes_hwnd->redraws = 2;
	ui_dock_redraw(TAB_AREA_SIDEBAR0);
}

// Modifiers of the mesh tab, a single node run on the mesh of an object with the result kept as its mesh

static ui_node_canvas_t *nodes_mesh_modifier_canvas = NULL;

// Node with its default values on a canvas of its own, linked in between a mesh input and output
ui_node_t *nodes_mesh_modifier_node(ui_node_t *def) {
	ui_node_canvas_t *c    = nodes_mesh_default_canvas(NULL);
	ui_node_t        *in   = c->nodes->buffer[0];
	ui_node_t        *out  = c->nodes->buffer[1];
	ui_node_t        *node = ui_nodes_make_node(def, NULL, c);
	any_array_push(c->nodes, node);
	c->links->buffer[0]->to_id = node->id;
	ui_node_link_t *l          = ALLOC_INIT(ui_node_link_t, {.id = 1, .from_id = node->id, .from_socket = 0, .to_id = out->id, .to_socket = 0});
	any_array_push(c->links, l);
	ui_nodes_node_changed      = NULL;
	nodes_mesh_modifier_canvas = c;
	return node;
}

void nodes_mesh_apply_modifier(mesh_object_t *o) {
	if (nodes_mesh_modifier_canvas == NULL || o->data->index_array->length == 0) {
		return;
	}
	mesh_data_t *old  = o->data;
	mesh_nodes_t temp = {.uid = o->base->uid, .canvas = nodes_mesh_modifier_canvas, .input = old, .output = old};
	mesh_data_t *out  = nodes_mesh_eval(&temp, o);
	if (out == NULL) {
		return;
	}
	if (!util_mesh_data_is_shared(old)) {
		sys_notify_on_next_frame(&util_mesh_delete_data_uncache, old);
	}
	// Nodes of the object are kept, they run again on their next change
	mesh_nodes_t *slot = nodes_mesh_find(o->base->uid);
	if (slot != NULL) {
		if (slot->output == slot->input) {
			slot->input = out;
		}
		slot->output = out;
	}
	nodes_mesh_set_data(o, out, nodes_mesh_eval_unwrap);
}

// Replaces the original mesh of an object whose nodes change it, the nodes run again once the mouse is up
bool nodes_mesh_set_input(mesh_object_t *o, mesh_data_t *data) {
	mesh_nodes_t *slot = nodes_mesh_find(o->base->uid);
	if (slot == NULL || slot->output == slot->input) {
		return false;
	}
	mesh_data_t *old = slot->input;
	slot->input      = data;
	if (old != data && util_mesh_data_owner(old) == -1 && !nodes_mesh_holds(old)) {
		sys_notify_on_next_frame(&util_mesh_delete_data_uncache, old);
	}
	slot->dirty                = true;
	nodes_mesh_refresh_pending = true;
	return true;
}

void nodes_mesh_layer_changed(slot_layer_t *l) {
	i32 index = g_project->_->layers != NULL ? array_index_of(g_project->_->layers, l) : -1;
	for (i32 i = 0; index >= 0 && nodes_mesh_slots != NULL && i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t      *slot  = nodes_mesh_slots->buffer[i];
		ui_node_t_array_t *nodes = nodes_mesh_all_nodes(slot->canvas);
		for (i32 j = 0; j < nodes->length; ++j) {
			ui_node_t *n = nodes->buffer[j];
			if ((string_equals(n->type, "LAYER_MASK") || string_equals(n->type, "MESH_DISPLACE")) && nodes_mesh_button(n, 0) == index) {
				slot->dirty                = true;
				nodes_mesh_refresh_pending = true;
				break;
			}
		}
		array_delete(nodes);
	}
}

// Rebuilds meshes with scene mesh nodes after other meshes changed or moved
void nodes_mesh_request_refresh() {
	nodes_mesh_refresh_pending = true;
}

static bool nodes_mesh_canvas_reads(ui_node_canvas_t *c, mesh_object_t *src, i32 depth) {
	for (i32 i = 0; i < c->nodes->length; ++i) {
		ui_node_t *n = c->nodes->buffer[i];
		if (string_equals(n->type, "MESH_OBJECT") && nodes_mesh_node_object(n) == src) {
			return true;
		}
		if (string_equals(n->type, "GROUP") && depth < NODES_MESH_MAX_DEPTH) {
			node_group_t *g = nodes_mesh_get_group(n->name);
			if (g != NULL && nodes_mesh_canvas_reads(g->canvas, src, depth + 1)) {
				return true;
			}
		}
	}
	return false;
}

void nodes_mesh_source_changed(mesh_object_t *src) {
	for (i32 i = 0; nodes_mesh_slots != NULL && i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t *slot = nodes_mesh_slots->buffer[i];
		if (nodes_mesh_canvas_reads(slot->canvas, src, 0)) {
			slot->dirty                = true;
			nodes_mesh_refresh_pending = true;
		}
	}
}

void nodes_mesh_refresh() {
	if (!nodes_mesh_refresh_pending || nodes_mesh_slots == NULL || mouse_down("left") || base_player) {
		return;
	}
	nodes_mesh_refresh_pending = false;
	for (i32 i = 0; i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t  *slot = nodes_mesh_slots->buffer[i];
		mesh_object_t *o    = nodes_mesh_object(slot->uid);
		// Undo swaps the textures of layers, which changes the hash of layer mask nodes
		if (o != NULL && (slot->dirty || nodes_mesh_has_node(slot->canvas, "MESH_OBJECT") || nodes_mesh_has_node(slot->canvas, "MESH_SCATTER") ||
		                  nodes_mesh_has_node(slot->canvas, "LAYER_MASK") || nodes_mesh_has_node(slot->canvas, "MESH_DISPLACE"))) {
			nodes_mesh_update(o, false);
		}
	}
}

// Rebuilds meshes whose scripts read the timeline frame
void nodes_mesh_frame_changed() {
	for (i32 i = 0; nodes_mesh_slots != NULL && i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t *slot = nodes_mesh_slots->buffer[i];
		if (slot->reads_frame && slot->frame != tab_timeline_selected_frame) {
			mesh_object_t *o = nodes_mesh_object(slot->uid);
			if (o != NULL) {
				nodes_mesh_update(o, false);
			}
		}
	}
}

void nodes_mesh_reset() {
	mesh_script_node_state_free(-1);
	mesh_scatter_clear(-1);
	sim_world_invalidate();
	if (nodes_mesh_slots == NULL) {
		return;
	}
	while (nodes_mesh_slots->length > 0) {
		mesh_nodes_t *slot  = array_pop(nodes_mesh_slots);
		mesh_data_t  *input = slot->output != slot->input ? slot->input : NULL;
		if (input != NULL && g_project->_->paint_objects != NULL && util_mesh_data_owner(input) == -1 && !nodes_mesh_holds(input)) {
			util_mesh_delete_data_uncache(input);
		}
	}
}

// Project files store the original meshes and the nodes, outputs are rebuilt on load
void nodes_mesh_export_begin() {
	g_project->mesh_nodes         = NULL;
	g_project->mesh_nodes_objects = NULL;
	g_project->mesh_groups        = NULL;
	for (i32 i = 0; g_project->_->mesh_groups != NULL && i < g_project->_->mesh_groups->length; ++i) {
		if (g_project->mesh_groups == NULL) {
			g_project->mesh_groups = any_array_create(0);
		}
		ui_node_canvas_t *c = util_clone_canvas(g_project->_->mesh_groups->buffer[i]->canvas);
		for (i32 j = 0; j < c->nodes->length; ++j) {
			export_arm_export_node(c->nodes->buffer[j], NULL);
		}
		any_array_push(g_project->mesh_groups, c);
	}
	if (nodes_mesh_slots == NULL) {
		return;
	}
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o    = g_project->_->paint_objects->buffer[i];
		mesh_nodes_t  *slot = nodes_mesh_get(o, false);
		if (slot == NULL || nodes_mesh_is_default(slot->canvas)) {
			continue;
		}
		if (g_project->mesh_nodes == NULL) {
			g_project->mesh_nodes         = any_array_create(0);
			g_project->mesh_nodes_objects = i32_array_create(0);
		}
		// Images are stored by name like in material nodes
		ui_node_canvas_t *c = util_clone_canvas(slot->canvas);
		for (i32 j = 0; j < c->nodes->length; ++j) {
			export_arm_export_node(c->nodes->buffer[j], NULL);
		}
		any_array_push(g_project->mesh_nodes, c);
		i32_array_push(g_project->mesh_nodes_objects, i);
		if (slot->output != slot->input) {
			slot->output = o->data;
			o->data      = slot->input;
		}
	}
}

void nodes_mesh_export_end() {
	if (nodes_mesh_slots == NULL) {
		return;
	}
	for (i32 i = 0; i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t  *slot = nodes_mesh_slots->buffer[i];
		mesh_object_t *o    = nodes_mesh_object(slot->uid);
		if (o != NULL && slot->output != slot->input && o->data == slot->input) {
			o->data = slot->output;
		}
	}
}

static ui_node_canvas_t *nodes_mesh_import_canvas(ui_node_canvas_t *c) {
	c = util_clone_canvas(c); // Project data is temporary
	import_arm_init_nodes(c->nodes);
	for (i32 j = 0; j < c->nodes->length; ++j) {
		ui_node_t *n = c->nodes->buffer[j];
		if ((string_equals(n->type, "MESH_OBJECT") || string_equals(n->type, "MESH_SCATTER")) && n->buttons->buffer[0]->default_value->length > 2) {
			n->buttons->buffer[0]->default_value->buffer[1] = -1; // Object uids are not kept in files
		}
	}
	return c;
}

void nodes_mesh_import() {
	g_project->_->mesh_groups = any_array_create(0);
	for (i32 i = 0; g_project->mesh_groups != NULL && i < g_project->mesh_groups->length; ++i) {
		ui_node_canvas_t *c = nodes_mesh_import_canvas(g_project->mesh_groups->buffer[i]);
		any_array_push(g_project->_->mesh_groups, ALLOC_INIT(node_group_t, {.canvas = c, .nodes = ui_nodes_create()}));
	}
	if (g_project->mesh_nodes == NULL || g_project->mesh_nodes_objects == NULL) {
		return;
	}
	for (i32 i = 0; i < g_project->mesh_nodes->length && i < g_project->mesh_nodes_objects->length; ++i) {
		i32 index = g_project->mesh_nodes_objects->buffer[i];
		if (index < 0 || index >= g_project->_->paint_objects->length) {
			continue;
		}
		mesh_object_t *o    = g_project->_->paint_objects->buffer[index];
		mesh_nodes_t  *slot = nodes_mesh_get(o, true);
		slot->canvas        = nodes_mesh_import_canvas(g_project->mesh_nodes->buffer[i]);
	}
	// Scene mesh nodes need all the canvases in place
	for (i32 i = 0; i < g_project->mesh_nodes->length && i < g_project->mesh_nodes_objects->length; ++i) {
		i32 index = g_project->mesh_nodes_objects->buffer[i];
		if (index >= 0 && index < g_project->_->paint_objects->length) {
			nodes_mesh_update(g_project->_->paint_objects->buffer[index], true);
		}
	}
}

// Script nodes are skipped until the scripts of a loaded project are trusted
bool nodes_mesh_canvases_have_script(ui_node_canvas_t_array_t *canvases) {
	for (i32 i = 0; canvases != NULL && i < canvases->length; ++i) {
		ui_node_canvas_t *c = canvases->buffer[i];
		for (i32 j = 0; c != NULL && j < c->nodes->length; ++j) {
			if (string_equals(c->nodes->buffer[j]->type, "MESH_SCRIPT")) {
				return true;
			}
		}
	}
	return false;
}

void nodes_mesh_update_scripts() {
	for (i32 i = 0; nodes_mesh_slots != NULL && i < nodes_mesh_slots->length; ++i) {
		mesh_nodes_t  *slot = nodes_mesh_slots->buffer[i];
		mesh_object_t *o    = nodes_mesh_object(slot->uid);
		if (o != NULL && nodes_mesh_has_node(slot->canvas, "MESH_SCRIPT")) {
			nodes_mesh_update(o, true);
		}
	}
}

ui_node_t *nodes_mesh_create_node_in(ui_node_canvas_t *canvas, ui_nodes_t *nodes, char *type) {
	nodes_mesh_init();
	if (string_equals(type, "MESH_OUTPUT")) {
		return NULL;
	}
	for (i32 i = 0; i < nodes_mesh_list->length; ++i) {
		ui_node_t_array_t *category = nodes_mesh_list->buffer[i];
		for (i32 j = 0; j < category->length; ++j) {
			if (string_equals(category->buffer[j]->type, type)) {
				ui_node_t *node = ui_nodes_make_node(category->buffer[j], nodes, canvas);
				any_array_push(canvas->nodes, node);
				return node;
			}
		}
	}
	return NULL;
}

ui_node_t *nodes_mesh_create_node(mesh_object_t *o, char *type) {
	mesh_nodes_t *slot = nodes_mesh_get(o, true);
	return nodes_mesh_create_node_in(slot->canvas, slot->nodes, type);
}

char *nodes_mesh_reference() {
	return "//\n"
	       "// Mesh nodes build the mesh of an object from its original mesh, each object has its own canvas with a\n"
	       "// pre-created MESH_INPUT (original mesh) and MESH_OUTPUT node. Build it with script_mesh_create_node_at(),\n"
	       "// script_mesh_get_node(), script_mesh_connect() and apply with script_mesh_update(). Node values are set with\n"
	       "// script_material_set_float/set_vector/set_button/set_text, which work on any node.\n"
	       "//\n"
	       "// MESH_SCRIPT runs a minic script on the mesh linked to its input, the script text is button 0:\n"
	       "//     mesh_geo_t *g = mesh_geo_input(); // Editable copy of the input, float g->pos[vertex_count * 3],\n"
	       "//                                       // g->nor[vertex_count * 3], g->tex[vertex_count * 2], int g->ind[index_count]\n"
	       "//     mesh_geo_output(g);               // Mesh passed on by the node, the input mesh when not called\n"
	       "//     Arrays are not bounds checked. Counts can be lowered, to grow a mesh fill a new mesh_geo_create(vertex_count, index_count).\n"
	       "//     Triangles are counter clockwise, a mesh fits the default view at a size of about 1.\n"
	       "//     mesh_geo_* functions return a new mesh and leave their arguments unchanged, meshes are freed when the script ends.\n"
	       "//     Except mesh_geo_append(dst, src, m), which adds src to dst in place (dst counts grow, false when its capacity is\n"
	       "//     full), transformed by float m[12]: the x, y, z axes then the translation. Use it to place many copies of a mesh.\n"
	       "//     mesh_geo_shape: 0 Box, 1 Sphere, 2 Cylinder, 3 Cone, 4 Torus, 5 Plane. mesh_geo_mirror axis: 0 X, 1 Y, 2 Z.\n"
	       "//     mesh_geo_boolean op: MESH_BOOLEAN_UNION, MESH_BOOLEAN_DIFFERENCE, MESH_BOOLEAN_INTERSECT. Rotations are in degrees.\n"
	       "//     Call mesh_geo_normals(g, smooth) after moving vertices. The input passes through when the script has an error.\n"
	       "//     Inputs: script_mesh_add_input(o, sc, \"VALUE\", \"Height\") adds a VALUE, VECTOR, RGBA or MESH socket after the mesh input\n"
	       "//     (socket 1, 2, ..), the Add button of the node does the same. The script reads them by name with\n"
	       "//     mesh_geo_input_value(\"Height\") and mesh_geo_input_vector(\"Offset\", i), i is 0 - 2 for x y z, 0 - 3 for r g b a.\n"
	       "//     Value, Math and Vector nodes can be linked into them.\n"
	       "//     script_timeline_get_frame() returns the timeline frame, a script that calls it is rerun when the frame changes.\n"
	       "//     Globals start over on every run. void *mesh_geo_state(int size) returns a zeroed block of size bytes that the\n"
	       "//     node keeps between its runs, to cache work such as simulated frames. A different size gives a new zeroed block,\n"
	       "//     store the inputs it was built from in it to tell when to start over.\n"
	       "//     A \"MESH\" input takes a second mesh, such as a MESH_OBJECT node (button 0 is the scene mesh index), read with\n"
	       "//     mesh_geo_t *path = mesh_geo_input_mesh(\"Path\"); it is in the space of the edited object, empty when not linked.\n"
	       "//     TEX_IMAGE (Image Texture) node: button 0 is the index of a project texture (Textures tab), outputs Color (0) and\n"
	       "//     Alpha (1). Link one into an RGBA or VALUE input and read its pixels with mesh_geo_image_t *img =\n"
	       "//     mesh_geo_input_image(\"Mask\"); img->width, img->height, mesh_geo_image_sample(img, u, v,\n"
	       "//     channel) samples the nearest pixel at a mesh uv (0 - 1, beyond for 16 and 32 bit layers).\n"
	       "//     The Alpha output gives alpha in all channels. An input without an image gives a 1x1 image of its value.\n"
	       "//     LAYER_MASK (Layer Mask) node: button 0 is the index of a project layer, reads like an image with the red channel\n"
	       "//     in all four, mesh_geo_input_image() of a VALUE input linked to it.\n"
	       "//     Example:\n"
	       "//     mesh_object_t *o = script_get_context()->paint_object;\n"
	       "//     ui_node_t *sc = script_mesh_create_node_at(o, \"MESH_SCRIPT\", 300.0, 100.0);\n"
	       "//     script_material_set_text(sc, 0, \"void main() {\\n"
	       "mesh_geo_t *g = mesh_geo_subdivide(mesh_geo_input(), 2);\\n"
	       "for (int i = 0; i < g->vertex_count; i++) {\\n"
	       "g->pos[i * 3 + 2] += sin(g->pos[i * 3] * 8.0) * 0.05;\\n"
	       "}\\n"
	       "g = mesh_geo_boolean(mesh_geo_normals(g, true), mesh_geo_shape(1, 0.8, 0.8, 0.8, 32), MESH_BOOLEAN_DIFFERENCE);\\n"
	       "mesh_geo_output(g);\\n"
	       "}\");\n"
	       "//     script_mesh_connect(o, script_mesh_get_node(o, \"MESH_INPUT\"), 0, sc, 0);\n"
	       "//     script_mesh_connect(o, sc, 0, script_mesh_get_node(o, \"MESH_OUTPUT\"), 0);\n"
	       "//     script_mesh_update(o);\n"
	       "//\n"
	       "// Groups: a group is a canvas shared by the project, placed on object canvases (and in other groups) as GROUP nodes.\n"
	       "//     script_mesh_group_create(\"Detail\");\n"
	       "//     ui_node_t *gin = script_mesh_group_get_node(\"Detail\", \"GROUP_INPUT\");\n"
	       "//     script_mesh_group_add_input(\"Detail\", gin, \"VALUE\", \"Levels\");\n"
	       "//     ui_node_t *sub = script_mesh_group_create_node_at(\"Detail\", \"MESH_SUBDIVIDE\", 250.0, 200.0);\n"
	       "//     script_mesh_group_connect(\"Detail\", gin, 0, sub, 0);\n"
	       "//     script_mesh_group_connect(\"Detail\", gin, 1, sub, 1);\n"
	       "//     script_mesh_group_connect(\"Detail\", sub, 0, script_mesh_group_get_node(\"Detail\", \"GROUP_OUTPUT\"), 0);\n"
	       "//     ui_node_t *gn = script_mesh_create_group_node_at(o, \"Detail\", 250.0, 200.0);\n"
	       "//     script_material_set_float(gn, 1, 1, 2.0); // Levels of this object\n"
	       "//     script_mesh_connect(o, script_mesh_get_node(o, \"MESH_INPUT\"), 0, gn, 0);\n"
	       "//     script_mesh_connect(o, gn, 0, script_mesh_get_node(o, \"MESH_OUTPUT\"), 0);\n"
	       "//     script_mesh_update(o);\n";
}
