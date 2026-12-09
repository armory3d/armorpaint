#include "../global.h"

mesh_geo_t *mesh_ocean_node_eval(ui_node_t *node) {
	mesh_geo_t    *g = nodes_mesh_eval_input(node, 0);
	mesh_object_t *o = nodes_mesh_eval_object;
	if (g->index_count == 0 || o == NULL) {
		return g;
	}
	nodes_mesh_eval_reads_frame = true;

	physics_ocean_t *ocean = sim_world_ocean(o->base->uid, node->id);
	if (ocean == NULL) {
		return g; // Not simulated yet
	}

	mat4_t world = o->base->transform->world;
	mat4_t inv   = mat4_inv(world);
	nodes_mesh_geo_transform(g, world);

	f32 ex = ocean->size_x / (f32)math_max(ocean->phys_res - 1, 1);
	f32 ey = ocean->size_y / (f32)math_max(ocean->phys_res - 1, 1);

	for (i32 i = 0; i < g->vertex_count; ++i) {
		f32 x = g->pos[i * 3];
		f32 y = g->pos[i * 3 + 1];
		f32 z = g->pos[i * 3 + 2];

		f32 u = fminf(fmaxf((x - ocean->min_x) / ocean->size_x, 0.0f), 1.0f);
		f32 v = fminf(fmaxf((y - ocean->min_y) / ocean->size_y, 0.0f), 1.0f);
		// Planar UVs aligned 1:1 with the ocean GPU shade map (v flipped to match Armory plane UV convention)
		g->tex[i * 2]     = u;
		g->tex[i * 2 + 1] = 1.0f - v;

		vec4_t disp = {0};
		physics_ocean_sample(ocean, x, y, &disp, NULL);
		g->pos[i * 3]     = x + disp.x;
		g->pos[i * 3 + 1] = y + disp.y;
		g->pos[i * 3 + 2] = z + disp.z;

		// Analytical displaced-surface macro normal via central differences (no costly normal-recalc roundtrip)
		f32 xl = fmaxf(x - ex, ocean->min_x);
		f32 xr = fminf(x + ex, ocean->min_x + ocean->size_x);
		f32 yd = fmaxf(y - ey, ocean->min_y);
		f32 yu = fminf(y + ey, ocean->min_y + ocean->size_y);

		vec4_t dl = {0}, dr = {0}, dd = {0}, du = {0};
		physics_ocean_sample(ocean, xl, y, &dl, NULL);
		physics_ocean_sample(ocean, xr, y, &dr, NULL);
		physics_ocean_sample(ocean, x, yd, &dd, NULL);
		physics_ocean_sample(ocean, x, yu, &du, NULL);

		f32    dx = fmaxf(xr - xl, 1e-5f);
		f32    dy = fmaxf(yu - yd, 1e-5f);
		vec4_t tx = {dx + (dr.x - dl.x), dr.y - dl.y, dr.z - dl.z, 0.0f};
		vec4_t ty = {du.x - dd.x, dy + (du.y - dd.y), du.z - dd.z, 0.0f};
		vec4_t n  = vec4_cross(tx, ty);
		f32    nl = vec4_len(n);
		if (nl > 1e-8f) {
			n = vec4_mult(n, (n.z < 0.0f ? -1.0f : 1.0f) / nl);
		}
		else {
			n = (vec4_t){0.0f, 0.0f, 1.0f, 0.0f};
		}
		g->nor[i * 3]     = n.x;
		g->nor[i * 3 + 1] = n.y;
		g->nor[i * 3 + 2] = n.z;
	}

	nodes_mesh_geo_transform(g, inv);
	return g;
}

void mesh_ocean_node_init() {
	ui_node_t *n = nodes_mesh_def(nodes_mesh_modifier, _tr("Ocean"), "MESH_OCEAN", 0xff4982a0, "MESH");
	nodes_mesh_def_mesh(n);
	nodes_mesh_def_value(n, _tr("Resolution"), 256, 64, 256, 1);
	nodes_mesh_def_value(n, _tr("Scale"), 1.0, 0.1, 10.0, 100);
	nodes_mesh_def_value(n, _tr("Wave Height"), 1.0, 0.0, 5.0, 100);
	nodes_mesh_def_value(n, _tr("Wind Speed"), 8.0, 0.5, 30.0, 100);
	nodes_mesh_def_value(n, _tr("Wind Angle"), 20.0, 0.0, 360.0, 10);
	nodes_mesh_def_value(n, _tr("Choppiness"), 1.2, 0.0, 2.5, 100);
	nodes_mesh_def_value(n, _tr("Alignment"), 2.0, 0.5, 8.0, 100);
	nodes_mesh_def_value(n, _tr("Foam"), 2.2, 0.0, 10.0, 100);
	nodes_mesh_def_value(n, _tr("Buoyancy"), 2.0, 0.0, 20.0, 100);
	nodes_mesh_def_value(n, _tr("Seed"), 1, 0, 100, 1);
	any_map_set(nodes_mesh_node_evals, "MESH_OCEAN", mesh_ocean_node_eval);
}
