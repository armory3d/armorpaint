
#include "../global.h"

static string_array_t *render_path_paint_additional(char *nor, char *pack) {
	static string_array_t ar = {0};
	ar.length                = 0;
	string_array_push(&ar, nor);
	string_array_push(&ar, pack);
	string_array_push(&ar, "texpaint_blend0");
	return &ar;
}

// Translucent surfaces are discarded from "main", painting still needs to hit them
static char *render_path_paint_depth() {
	return render_path_base_has_paint_depth() ? "main_paint" : "main";
}

static bool render_path_paint_uses_gbuffer0() {
	if (g_context->xray || g_config->brush_angle_reject || context_is_decal()) {
		return true;
	}
	if (g_context->brush_mask_image != NULL && (g_context->tool == TOOL_TYPE_BRUSH || g_context->tool == TOOL_TYPE_ERASER)) {
		return true;
	}
	if (g_context->tool == TOOL_TYPE_FILL && g_context->fill_type == FILL_TYPE_ANGLE) {
		return true;
	}
	return false;
}

bool             render_path_paint_dilated               = true;
mesh_object_t   *render_path_paint_painto                = NULL;
mesh_object_t   *render_path_paint_planeo                = NULL;
u8_array_t      *render_path_paint_visibles              = NULL;
bool             render_path_paint_merged_object_visible = false;
vec4_t           render_path_paint_mirror                = {1.0, 1.0, 1.0, 1.0};
f32_array_t     *render_path_paint_saved_ortho           = NULL;
render_target_t *_render_path_paint_texpaint;
render_target_t *_render_path_paint_texpaint_nor;
render_target_t *_render_path_paint_texpaint_pack;
render_target_t *_render_path_paint_texpaint_undo;
render_target_t *_render_path_paint_texpaint_nor_undo;
render_target_t *_render_path_paint_texpaint_pack_undo;
bake_type_t      _render_path_paint_bake_type;

void render_path_paint_init() {

	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_blend0";
		t->width           = config_get_texture_res_x();
		t->height          = config_get_texture_res_y();
		t->format          = "R8";
		render_path_create_render_target(t);
	}
	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_blend1";
		t->width           = config_get_texture_res_x();
		t->height          = config_get_texture_res_y();
		t->format          = "R8";
		render_path_create_render_target(t);
	}
	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_colorid";
		t->width           = 1;
		t->height          = 1;
		t->format          = "RGBA32";
		render_path_create_render_target(t);
	}
	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_picker";
		t->width           = 1;
		t->height          = 1;
		t->format          = "RGBA32";
		render_path_create_render_target(t);
	}
	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_nor_picker";
		t->width           = 1;
		t->height          = 1;
		t->format          = "RGBA32";
		render_path_create_render_target(t);
	}
	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_pack_picker";
		t->width           = 1;
		t->height          = 1;
		t->format          = "RGBA32";
		render_path_create_render_target(t);
	}
	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_uv_picker";
		t->width           = 1;
		t->height          = 1;
		t->format          = "RGBA32";
		render_path_create_render_target(t);
	}
	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_posnortex_picker0";
		t->width           = 1;
		t->height          = 1;
		t->format          = "RGBA128";
		render_path_create_render_target(t);
	}
	{
		render_target_t *t = render_target_create();
		t->name            = "texpaint_posnortex_picker1";
		t->width           = 1;
		t->height          = 1;
		t->format          = "RGBA128";
		render_path_create_render_target(t);
	}

	render_path_load_shader("Scene/copy_mrt3_pass/copy_mrt3_pass");
	render_path_load_shader("Scene/copy_mrt3_pass/copy_mrt3RGBA64_pass");
}

void render_path_paint_draw_fullscreen_triangle() {
	// Vertices are mangled in vertex shader to form a fullscreen triangle,
	// so plane transform does not matter
	if (make_material_paint_scon != NULL) {
		mesh_object_draw(scene_get_child(".Plane")->ext, make_material_paint_scon, _render_path_bind_params);
	}
	render_path_end();
}

// The merged mesh is painted unless an object mask selects a single object
mesh_object_t *render_path_paint_target() {
	mesh_object_t *merged = g_context->merged_object;
	if (merged != NULL && merged->base->visible) {
		return merged;
	}
	mesh_object_t *o = g_context->paint_object;
	return o->base->visible && make_material_is_default(o->material) ? o : NULL;
}

bool render_path_paint_mirrored() {
	return render_path_paint_mirror.x < 0.0 || render_path_paint_mirror.y < 0.0 || render_path_paint_mirror.z < 0.0;
}

// Decal and text stamps painted in a mirrored pass are reflected along with the mesh, which reads as mirror writing or upside down.
// With symmetry flip enabled, returns the stamp axes to flip back so the copy lands in the mirrored spot but stays readable and upright.
vec2_t render_path_paint_decal_mirror(object_t *object) {
	if (!g_context->sym_flip || !render_path_paint_mirrored()) {
		return (vec2_t){1.0, 1.0};
	}
	// The mesh is mirrored by negating its local scale, reflect the camera up vector the same way in world space
	mat4_t w      = (object != NULL ? object : g_context->paint_object->base)->transform->world;
	vec4_t axes[] = {{w.m[0], w.m[1], w.m[2], 0.0}, {w.m[4], w.m[5], w.m[6], 0.0}, {w.m[8], w.m[9], w.m[10], 0.0}};
	f32    flip[] = {render_path_paint_mirror.x, render_path_paint_mirror.y, render_path_paint_mirror.z};
	vec4_t up     = camera_object_up_world(scene_camera);
	vec4_t up_m   = up;
	i32    count  = 0;
	for (i32 i = 0; i < 3; ++i) {
		if (flip[i] < 0.0) {
			vec4_t a = vec4_norm(axes[i]);
			up_m     = vec4_sub(up_m, vec4_mult(a, 2.0 * vec4_dot(up_m, a)));
			count++;
		}
	}
	bool flip_v = vec4_dot(up_m, up) < 0.0;    // Turned upside down, flip it back up
	bool flip_u = ((count % 2) == 1) != flip_v; // Odd mirror count reverses handedness, one axis has to absorb it
	return (vec2_t){flip_u ? -1.0 : 1.0, flip_v ? -1.0 : 1.0};
}

vec4_t render_path_paint_mirror_begin(mesh_object_t *o) {
	transform_t *t     = o->base->transform;
	vec4_t       scale = t->scale;
	if (render_path_paint_mirrored()) {
		t->scale = (vec4_t){scale.x * render_path_paint_mirror.x, scale.y * render_path_paint_mirror.y, scale.z * render_path_paint_mirror.z, scale.w};
		transform_build_matrix(t);
	}
	return scale;
}

void render_path_paint_mirror_end(mesh_object_t *o, vec4_t scale) {
	if (render_path_paint_mirrored()) {
		o->base->transform->scale = scale;
		transform_build_matrix(o->base->transform);
	}
}

static void render_path_paint_draw_object(mesh_object_t *o) {
	vec4_t scale = render_path_paint_mirror_begin(o);
	mesh_object_draw(o, make_material_paint_scon, _render_path_bind_params);
	render_path_paint_mirror_end(o, scale);
}

static bool render_path_paint_aabb_in_brush(mat4_t world, f32 x0, f32 y0, f32 z0, f32 x1, f32 y1, f32 z1, f32 bx0, f32 by0, f32 bx1, f32 by1, f32 r) {
	f32    cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, cz = (z0 + z1) * 0.5f;
	f32    hx = (x1 - x0) * 0.5f, hy = (y1 - y0) * 0.5f, hz = (z1 - z0) * 0.5f;
	f32    wcx   = world.m[0] * cx + world.m[4] * cy + world.m[8] * cz + world.m[12];
	f32    wcy   = world.m[1] * cx + world.m[5] * cy + world.m[9] * cz + world.m[13];
	f32    wcz   = world.m[2] * cx + world.m[6] * cy + world.m[10] * cz + world.m[14];
	f32    whx   = fabsf(world.m[0]) * hx + fabsf(world.m[4]) * hy + fabsf(world.m[8]) * hz + r;
	f32    why   = fabsf(world.m[1]) * hx + fabsf(world.m[5]) * hy + fabsf(world.m[9]) * hz + r;
	f32    whz   = fabsf(world.m[2]) * hx + fabsf(world.m[6]) * hy + fabsf(world.m[10]) * hz + r;
	f32    ex[2] = {wcx - whx, wcx + whx};
	f32    ey[2] = {wcy - why, wcy + why};
	f32    ez[2] = {wcz - whz, wcz + whz};
	f32    sx0 = 1e30f, sy0 = 1e30f, sx1 = -1e30f, sy1 = -1e30f;
	mat4_t vp = scene_camera->vp;
	for (i32 i = 0; i < 8; ++i) {
		f32 x = ex[i & 1], y = ey[(i >> 1) & 1], z = ez[(i >> 2) & 1];
		f32 cw = vp.m[3] * x + vp.m[7] * y + vp.m[11] * z + vp.m[15];
		if (cw <= 0.001f) {
			return true;
		}
		f32 inv_w = 0.5f / cw;
		f32 sx    = (vp.m[0] * x + vp.m[4] * y + vp.m[8] * z + vp.m[12]) * inv_w + 0.5f;
		f32 sy    = -(vp.m[1] * x + vp.m[5] * y + vp.m[9] * z + vp.m[13]) * inv_w + 0.5f;
		if (sx < sx0)
			sx0 = sx;
		if (sy < sy0)
			sy0 = sy;
		if (sx > sx1)
			sx1 = sx;
		if (sy > sy1)
			sy1 = sy;
	}
	return sx1 >= bx0 && sx0 <= bx1 && sy1 >= by0 && sy0 <= by1;
}

static void render_path_paint_draw_object_culled(mesh_object_t *o) {
	mesh_data_t *data = o->data;
	if (data->_->skin_blob != NULL || data->index_array == NULL || data->index_array->length < MESH_CHUNK_INDICES * 2) {
		render_path_paint_draw_object(o);
		return;
	}
	mesh_data_ensure_chunks(data);
	i32 num_chunks = data->_->chunk_count;
	if (num_chunks <= 0 || data->_->chunk_bounds == NULL) {
		render_path_paint_draw_object(o);
		return;
	}

	transform_t *t = o->base->transform;
	transform_update(t);
	f32 bx0 = fminf(g_context->paint_vec.x, g_context->last_paint_vec_x);
	f32 bx1 = fmaxf(g_context->paint_vec.x, g_context->last_paint_vec_x);
	f32 by0 = fminf(g_context->paint_vec.y, g_context->last_paint_vec_y);
	f32 by1 = fmaxf(g_context->paint_vec.y, g_context->last_paint_vec_y);
	f32 r   = uniforms_ext_f32_link(NULL, NULL, "_brush_radius") * 1.05f + 0.001f;
	f32 f   = data->scale_pos / 32767.0f;

	static int *starts = NULL;
	static int *counts = NULL;
	static i32  cap    = 0;
	if (num_chunks > cap) {
		starts = realloc(starts, (size_t)num_chunks * sizeof(int));
		counts = realloc(counts, (size_t)num_chunks * sizeof(int));
		cap    = num_chunks;
	}

	i32        ind_len     = data->index_array->length;
	const i16 *bounds      = data->_->chunk_bounds;
	i32        range_count = 0;
	for (i32 c = 0; c < num_chunks; ++c) {
		const i16 *b = bounds + (size_t)c * 6;
		if (render_path_paint_aabb_in_brush(t->world, b[0] * f, b[1] * f, b[2] * f, b[3] * f, b[4] * f, b[5] * f, bx0, by0, bx1, by1, r)) {
			i32 s   = c * MESH_CHUNK_INDICES;
			i32 len = ind_len - s;
			if (len > MESH_CHUNK_INDICES) {
				len = MESH_CHUNK_INDICES;
			}
			if (range_count > 0 && starts[range_count - 1] + counts[range_count - 1] == s) {
				counts[range_count - 1] += len;
			}
			else {
				starts[range_count] = s;
				counts[range_count] = len;
				range_count++;
			}
		}
	}

	if (range_count == 0) {
		return;
	}

	uniforms_pos_unpack = data->scale_pos;
	uniforms_tex_unpack = data->scale_tex;
	if (make_material_paint_scon->_->pipe != _mesh_object_last_pipeline) {
		gpu_set_pipeline(make_material_paint_scon->_->pipe);
		_mesh_object_last_pipeline = make_material_paint_scon->_->pipe;
	}
	uniforms_set_context_consts(make_material_paint_scon, _render_path_bind_params);
	uniforms_set_obj_consts(make_material_paint_scon, o->base);
	gpu_set_vertex_buffer(data->_->vertex_buffer);
	gpu_set_index_buffer(data->_->index_buffer);
	gpu_draw_indexed(starts, counts, range_count);
}

// Texture space, the whole mesh is drawn wherever the camera looks
void render_path_paint_draw_target() {
	mesh_object_t *o = render_path_paint_target();
	if (o != NULL && make_material_paint_scon != NULL) {
		_mesh_object_last_pipeline = NULL;
		if (o == g_context->merged_object && render_path_paint_mirrored()) {
			mesh_object_t_array_t *objects = util_mesh_get_merged_objects();
			for (i32 i = 0; objects != NULL && i < objects->length; ++i) {
				mesh_object_t *p = objects->buffer[i];
				if (p->data->index_array->length > 0) {
					render_path_paint_draw_object(p);
				}
			}
		}
		else if (!render_path_paint_mirrored() && !g_context->paint2d && !g_context->xray && !context_is_brush_camera_align() && !context_is_pixel_snap() &&
		         !g_context->material_preview && !gpu_vertex_textures && !util_mesh_udim_active() && g_context->layer->fill_material == NULL &&
		         !slot_layer_is_path(g_context->layer) &&
		         (g_context->tool == TOOL_TYPE_BRUSH || g_context->tool == TOOL_TYPE_ERASER || g_context->tool == TOOL_TYPE_CLONE ||
		          g_context->tool == TOOL_TYPE_BLUR) &&
		         g_context->last_paint_vec_x >= 0.0f && g_context->last_paint_vec_y >= 0.0f) {
			render_path_paint_draw_object_culled(o);
		}
		else {
			render_path_paint_draw_object(o);
		}
	}
	render_path_end();
}

static mesh_object_t *render_path_paint_fill_object  = NULL; // Picked on mesh fill stroke start
static gpu_buffer_t  *render_path_paint_fill_indices = NULL; // Submesh fill, triangles connected to the clicked one

static void render_path_paint_pick_fill_submesh() {
	if (render_path_paint_fill_indices != NULL) {
		gpu_delete_buffer(render_path_paint_fill_indices);
		render_path_paint_fill_indices = NULL;
	}
	mesh_object_t *o = render_path_paint_fill_object;
	if (o == NULL) {
		return;
	}
	ray_t *ray = raycast_get_ray(mouse_view_x(), mouse_view_y(), scene_camera);
	i32    tri = util_mesh_raycast_triangle(o, ray);
	if (tri < 0) {
		return;
	}
	u32_array_t *indices           = util_mesh_connected_indices(o->data, tri);
	render_path_paint_fill_indices = gpu_create_index_buffer(indices->length);
	mesh_data_build_indices(render_path_paint_fill_indices, indices);
	array_delete(indices);
}

// Mesh fill, only the clicked paint object is drawn, submesh fill only its clicked connected part
static void render_path_paint_draw_fill_object() {
	mesh_object_t *o       = render_path_paint_fill_object;
	mesh_object_t *target  = render_path_paint_target();
	bool           merged  = target != NULL && target == g_context->merged_object;
	bool           painted = o != NULL && (merged || o == target) && array_index_of(g_project->_->paint_objects, o) >= 0;
	bool           submesh = g_context->fill_type == FILL_TYPE_SUBMESH;
	if (submesh && render_path_paint_fill_indices == NULL) {
		painted = false;
	}
	if (painted && o->base->visible && make_material_is_default(o->material) && make_material_paint_scon != NULL) {
		_mesh_object_last_pipeline = NULL;
		gpu_buffer_t *indices      = o->data->_->index_buffer;
		if (submesh) {
			o->data->_->index_buffer = render_path_paint_fill_indices;
		}
		render_path_paint_draw_object(o);
		o->data->_->index_buffer = indices;
	}
	render_path_end();
}

void render_path_paint_commands_particle(i32 tid, char *texpaint, bool is_mask) {
	// Paint pass per particle
	i32 drawn = 0;
	for (i32 _pi = 0; _pi < 32; ++_pi) {
		if (g_context->particles[_pi].timer == NULL || g_context->particles[_pi].hit_x == 0) {
			continue;
		}
		g_context->particle_index      = _pi;
		g_context->particle_hit_x      = g_context->particles[_pi].hit_x;
		g_context->particle_hit_y      = g_context->particles[_pi].hit_y;
		g_context->particle_hit_z      = g_context->particles[_pi].hit_z;
		g_context->last_particle_hit_x = g_context->particles[_pi].hit_last_x;
		g_context->last_particle_hit_y = g_context->particles[_pi].hit_last_y;
		g_context->last_particle_hit_z = g_context->particles[_pi].hit_last_z;
		if (is_mask) {
			tid = g_context->layer->parent->id;
			if (slot_layer_is_group(g_context->layer->parent)) {
				for (i32 i = 0; i < slot_layer_get_children(g_context->layer->parent)->length; ++i) {
					slot_layer_t *c = slot_layer_get_children(g_context->layer->parent)->buffer[i];
					tid             = c->id;
					break;
				}
			}
		}

		if (drawn > 0) {
			render_path_set_target("texpaint_blend1", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
			render_path_bind_target("texpaint_blend0", "tex");
			render_path_draw_shader("Scene/copy_pass/copyR8_pass");
		}
		drawn++;

		render_path_set_target(texpaint, render_path_paint_additional(string_tmp("texpaint_nor%d", tid), string_tmp("texpaint_pack%d", tid)), NULL,
		                       GPU_CLEAR_NONE, 0, 0.0);
		render_path_bind_target(render_path_paint_depth(), "gbufferD");
		if (render_path_paint_uses_gbuffer0()) {
			render_path_bind_target("gbuffer0", "gbuffer0");
		}
		render_path_bind_target("texpaint_blend1", "paintmask");
		if (g_context->colorid_picked) {
			render_path_bind_target("texpaint_colorid", "texpaint_colorid");
		}
		render_path_paint_draw_target();
	}
}

static void render_path_paint_ref_target(char *name, char *format) {
	render_target_t *rt = any_map_get(render_path_render_targets, name);
	if (rt != NULL && (rt->width != config_get_texture_res_x() || rt->height != config_get_texture_res_y() || !string_equals(rt->format, format))) {
		gpu_delete_texture(rt->_image);
		map_delete(render_path_render_targets, name);
		rt = NULL;
	}
	if (rt == NULL) {
		render_target_t *t = render_target_create();
		t->name            = name;
		t->width           = config_get_texture_res_x();
		t->height          = config_get_texture_res_y();
		t->format          = format;
		render_path_create_render_target(t);
	}
}

static void render_path_paint_ref_snapshot(i32 tid, bool is_mask) {
	if (is_mask) {
		render_path_paint_ref_target("texpaint_ref", "RGBA32");
		render_path_set_target("texpaint_ref", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
		render_path_bind_target(string_tmp("texpaint%d", tid), "tex");
		render_path_draw_shader("Scene/copy_pass/copy_pass");
		return;
	}
	char *format = base_bits == TEXTURE_BITS_BITS8 ? "RGBA32" : "RGBA64";
	render_path_paint_ref_target("texpaint_ref", format);
	render_path_paint_ref_target("texpaint_nor_ref", format);
	render_path_paint_ref_target("texpaint_pack_ref", format);
	string_array_t *additional = any_array_create_from_raw_tmp(
	    (void *[]){
	        "texpaint_nor_ref",
	        "texpaint_pack_ref",
	    },
	    2);
	render_path_set_target("texpaint_ref", additional, NULL, GPU_CLEAR_NONE, 0, 0.0);
	render_path_bind_target(string_tmp("texpaint%d", tid), "tex0");
	render_path_bind_target(string_tmp("texpaint_nor%d", tid), "tex1");
	render_path_bind_target(string_tmp("texpaint_pack%d", tid), "tex2");
	char *pipe = string_equals(format, "RGBA32") ? "copy_mrt3_pass" : "copy_mrt3RGBA64_pass";
	render_path_draw_shader(string_tmp("Scene/copy_mrt3_pass/%s", pipe));
}

// Clone source for the visible layers mode
static void render_path_paint_clone_snapshot() {
	layers_flatten(false, NULL);
	char *format = base_bits == TEXTURE_BITS_BITS8 ? "RGBA32" : "RGBA64";
	render_path_paint_ref_target("texpaint_ref", format);
	render_path_paint_ref_target("texpaint_nor_ref", format);
	render_path_paint_ref_target("texpaint_pack_ref", format);
	string_array_t *additional = any_array_create_from_raw_tmp(
	    (void *[]){
	        "texpaint_nor_ref",
	        "texpaint_pack_ref",
	    },
	    2);
	render_path_set_target("texpaint_ref", additional, NULL, GPU_CLEAR_NONE, 0, 0.0);
	render_path_bind_target("expa", "tex0");
	render_path_bind_target("expb", "tex1");
	render_path_bind_target("expc", "tex2");
	char *pipe = string_equals(format, "RGBA32") ? "copy_mrt3_pass" : "copy_mrt3RGBA64_pass";
	render_path_draw_shader(string_tmp("Scene/copy_mrt3_pass/%s", pipe));
}

// Renders object ids and returns the paint object under the cursor, NULL on a miss.
// Expects the cursor tool with pick_object_id set, the paint material is parsed for it here.
static mesh_object_t *render_path_paint_pick_object() {
	viewport_mode_t _viewport_mode = g_context->viewport_mode;
	g_context->viewport_mode       = VIEWPORT_MODE_OBJECT_ID;
	make_material_parse_mesh_material();

	// Objects with assigned material do not write object id
	shader_data_t *base_material     = g_project->_->materials->buffer[0]->data;
	any_array_t   *_object_materials = any_array_create(g_project->_->paint_objects->length);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *o             = g_project->_->paint_objects->buffer[i];
		_object_materials->buffer[i] = o->material;
		o->material                  = base_material;
	}

	render_path_base_draw_gbuffer();

	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		g_project->_->paint_objects->buffer[i]->material = _object_materials->buffer[i];
	}

	g_context->viewport_mode = _viewport_mode;
	make_material_parse_mesh_material();

	g_context->pdirty = 1;
	make_material_parse_paint_material(false);
	render_path_set_target("texpaint_picker", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	render_path_bind_target("gbuffer1", "gbuffer1");
	render_path_bind_target("gbuffer2", "gbuffer2");
	render_path_paint_draw_fullscreen_triangle();

	render_target_t *rt    = any_map_get(render_path_render_targets, "texpaint_picker");
	buffer_t        *pixel = gpu_get_texture_pixels(rt->_image);
	if (buffer_get_u8(pixel, 3) > 0) {
		i32 r_byte = buffer_get_u8(pixel, 0);
		i32 g_byte = buffer_get_u8(pixel, 1);
		i32 index  = r_byte + g_byte * 256 - 1;
		if (index >= 0 && index < g_project->_->paint_objects->length) {
			return g_project->_->paint_objects->buffer[index];
		}
	}
	return NULL;
}

void render_path_paint_commands_paint(bool dilation) {
	i32 tid = g_context->layer->id;

	bool picking_tool = g_context->tool == TOOL_TYPE_COLORID || g_context->tool == TOOL_TYPE_PICKER || g_context->tool == TOOL_TYPE_MATERIAL ||
	                    g_context->tool == TOOL_TYPE_CURSOR;
	if (g_context->layer->texpaint_sculpt != NULL && !picking_tool && !g_context->material_preview) {
		render_path_sculpt_commands();
		return;
	}

	if (g_context->pdirty <= 0) {
		return;
	}

	if (g_context->brush_time == 0 && g_context->tool != TOOL_TYPE_PARTICLE && !g_context->pick_pos_nor_tex) {
		g_context->brush_blend_dirty = true;
	}

	if (g_context->tool == TOOL_TYPE_COLORID) {
		render_path_set_target("texpaint_colorid", NULL, NULL, GPU_CLEAR_COLOR, 0xff000000, 0.0);
		render_path_bind_target("gbuffer2", "gbuffer2");
		render_path_paint_draw_fullscreen_triangle();
		render_target_t *rt             = any_map_get(render_path_render_targets, "texpaint_colorid");
		buffer_t        *a              = gpu_get_texture_pixels(rt->_image);
		g_context->colorid_picked_color = color_set_rb(g_context->colorid_picked_color, buffer_get_u8(a, 0));
		g_context->colorid_picked_color = color_set_gb(g_context->colorid_picked_color, buffer_get_u8(a, 1));
		g_context->colorid_picked_color = color_set_bb(g_context->colorid_picked_color, buffer_get_u8(a, 2));
		ui_header_handle->redraws       = 2;
		ui_toolbar_handle->redraws      = 1;
	}
	else if (g_context->tool == TOOL_TYPE_PICKER || g_context->tool == TOOL_TYPE_MATERIAL) {
		if (g_context->pick_pos_nor_tex) {
			if (g_context->paint2d) {
				string_array_t *additional = any_array_create_from_raw(
				    (void *[]){
				        "gbuffer1",
				        "gbuffer2",
				    },
				    2);
				render_path_set_target("gbuffer0", additional, "main", GPU_CLEAR_NONE, 0, 0.0);
				render_path_base_draw_meshes(render_path_base_mesh_scon(0), true);
			}
			string_array_t *additional = any_array_create_from_raw(
			    (void *[]){
			        "texpaint_posnortex_picker1",
			    },
			    1);
			render_path_set_target("texpaint_posnortex_picker0", additional, NULL, GPU_CLEAR_NONE, 0, 0.0);
			render_path_bind_target("gbuffer2", "gbuffer2");
			render_path_bind_target("main", "gbufferD");
			render_path_paint_draw_fullscreen_triangle();
			render_target_t *picker0                    = any_map_get(render_path_render_targets, "texpaint_posnortex_picker0");
			render_target_t *picker1                    = any_map_get(render_path_render_targets, "texpaint_posnortex_picker1");
			gpu_texture_t   *texpaint_posnortex_picker0 = picker0->_image;
			gpu_texture_t   *texpaint_posnortex_picker1 = picker1->_image;
			buffer_t        *a                          = gpu_get_texture_pixels(texpaint_posnortex_picker0);
			buffer_t        *b                          = gpu_get_texture_pixels(texpaint_posnortex_picker1);
			g_context->posx_picked                      = buffer_get_f32(a, 0);
			g_context->posy_picked                      = buffer_get_f32(a, 4);
			g_context->posz_picked                      = buffer_get_f32(a, 8);
			g_context->uvx_picked                       = buffer_get_f32(a, 12);
			g_context->norx_picked                      = buffer_get_f32(b, 0);
			g_context->nory_picked                      = buffer_get_f32(b, 4);
			g_context->norz_picked                      = buffer_get_f32(b, 8);
			g_context->uvy_picked                       = buffer_get_f32(b, 12);
		}
		else {
			tid          = g_context->layer->id;
			bool is_mask = slot_layer_is_mask(g_context->layer);
			if (is_mask) {
				string_array_t *additional = any_array_create_from_raw(
				    (void *[]){
				        "texpaint_uv_picker",
				    },
				    1);
				render_path_set_target("texpaint_picker", additional, NULL, GPU_CLEAR_NONE, 0, 0.0);
				render_path_bind_target("gbuffer2", "gbuffer2");
				render_path_bind_target(string_tmp("texpaint%d", tid), "texpaint");
				render_path_paint_draw_fullscreen_triangle();
			}
			else {
				string_array_t *additional = any_array_create_from_raw(
				    (void *[]){
				        "texpaint_nor_picker",
				        "texpaint_pack_picker",
				        "texpaint_uv_picker",
				    },
				    3);
				render_path_set_target("texpaint_picker", additional, NULL, GPU_CLEAR_NONE, 0, 0.0);
				render_path_bind_target("gbuffer2", "gbuffer2");
				bool use_live_layer = g_context->tool == TOOL_TYPE_MATERIAL;
				if (use_live_layer) {
					render_path_paint_use_live_layer(true);
				}
				render_path_bind_target(string_tmp("texpaint%d", tid), "texpaint");
				render_path_bind_target(string_tmp("texpaint_nor%d", tid), "texpaint_nor");
				render_path_bind_target(string_tmp("texpaint_pack%d", tid), "texpaint_pack");
				render_path_paint_draw_fullscreen_triangle();
				if (use_live_layer) {
					render_path_paint_use_live_layer(false);
				}
			}
			ui_header_handle->redraws = 2;
			ui_dock_redraw(2);

			render_target_t *texpaint_picker    = any_map_get(render_path_render_targets, "texpaint_picker");
			render_target_t *texpaint_uv_picker = any_map_get(render_path_render_targets, "texpaint_uv_picker");
			buffer_t        *a                  = gpu_get_texture_pixels(texpaint_picker->_image);
			buffer_t        *d                  = gpu_get_texture_pixels(texpaint_uv_picker->_image);

			if (g_context->color_picker_callback != NULL) {
				g_context->color_picker_callback(g_context->picked_color);
			}

			// Picked surface values
			g_context->picked_color->base    = color_set_rb(g_context->picked_color->base, buffer_get_u8(a, 0));
			g_context->picked_color->base    = color_set_gb(g_context->picked_color->base, buffer_get_u8(a, 1));
			g_context->picked_color->base    = color_set_bb(g_context->picked_color->base, buffer_get_u8(a, 2));
			g_context->picked_color->opacity = buffer_get_u8(a, 3) / 255.0;
			g_context->uvx_picked            = buffer_get_u8(d, 0) / 255.0;
			g_context->uvy_picked            = buffer_get_u8(d, 1) / 255.0;

			if (!is_mask) {
				render_target_t *texpaint_nor_picker  = any_map_get(render_path_render_targets, "texpaint_nor_picker");
				render_target_t *texpaint_pack_picker = any_map_get(render_path_render_targets, "texpaint_pack_picker");
				buffer_t        *b                    = gpu_get_texture_pixels(texpaint_nor_picker->_image);
				buffer_t        *c                    = gpu_get_texture_pixels(texpaint_pack_picker->_image);
				g_context->picked_color->normal       = color_set_rb(g_context->picked_color->normal, buffer_get_u8(b, 0));
				g_context->picked_color->normal       = color_set_gb(g_context->picked_color->normal, buffer_get_u8(b, 1));
				g_context->picked_color->normal       = color_set_bb(g_context->picked_color->normal, buffer_get_u8(b, 2));
				g_context->picked_color->occlusion    = buffer_get_u8(c, 0) / 255.0;
				g_context->picked_color->roughness    = buffer_get_u8(c, 1) / 255.0;
				g_context->picked_color->metallic     = buffer_get_u8(c, 2) / 255.0;
				g_context->picked_color->height       = buffer_get_u8(c, 3) / 255.0;

				// Pick material
				if (g_context->color_picker_callback == NULL) {
					// matid % 3 == 0 - normal, 1 - emission, 2 - subsurface
					i32 id    = buffer_get_u8(b, 3);
					i32 matid = math_floor((id - (id % 3)) / 3.0);
					for (i32 i = 0; i < g_project->_->materials->length; ++i) {
						slot_material_t *m = g_project->_->materials->buffer[i];
						if (m->id == matid) {
							if (g_context->picker_select_material) {
								context_set_material(m);
							}
							g_context->materialid_picked = matid;
							break;
						}
					}
				}
			}

			if (g_context->tool == TOOL_TYPE_PICKER && g_context->color_picker_callback == NULL && !g_context->picker_select_material) {
				tab_materials_apply_picked_color(g_context->picked_color);
			}

			// Update fill layers which are using materials containing a PICKER node
			slot_material_t *_material = g_context->material;
			for (i32 i = 0; i < g_project->_->materials->length; ++i) {
				slot_material_t *m          = g_project->_->materials->buffer[i];
				bool             has_picker = false;
				for (i32 j = 0; j < m->canvas->nodes->length; ++j) {
					ui_node_t *node = m->canvas->nodes->buffer[j];
					if (string_equals(node->type, "PICKER")) {
						has_picker = true;
						break;
					}
				}
				if (has_picker) {
					g_context->material = m;
					layers_update_fill_layers();
					util_render_make_material_preview();
					ui_dock_redraw(TAB_AREA_SIDEBAR1);
				}
			}
			g_context->material = _material;
		}
	}
	else if (g_context->tool == TOOL_TYPE_CURSOR) {
		if (g_context->pick_object_id) {
			mesh_object_t *o   = render_path_paint_pick_object();
			bool           hit = o != NULL;
			if (hit) {
				if (keyboard_down("shift")) {
					// Added to the selection, the clicked mesh becomes the active one
					tab_meshes_add_objects(any_array_create_from_raw((void *[]){o}, 1));
					g_context->paint_object = o;
				}
				else {
					// Only the clicked mesh stays selected
					g_context->paint_object = o;
					tab_meshes_select_objects(any_array_create_from_raw((void *[]){o}, 1));
				}
				context_deselected_uid    = -1;
				ui_header_handle->redraws = 2;
				tab_meshes_reveal_slot(g_context->paint_object);

				// g_context->layer->object_mask = index + 1;
				// context_set_layer(g_context->layer);
				// make_material_parse_mesh_material();
				// layers_set_object_mask();

				base_redraw_status();
			}
			if (!hit && !keyboard_down("shift")) {
				// Nothing to outline, the mesh stays selected in the meshes tab
				context_deselected_uid = g_context->paint_object->base->uid;
				g_context->ddirty      = 2;
			}

			g_context->pick_object_id = false;
			make_material_parse_paint_material(false);
			render_path_base_draw_gbuffer();
		}
	}
	else {
		bool mesh_fill = g_context->tool == TOOL_TYPE_FILL && (g_context->fill_type == FILL_TYPE_MESH || g_context->fill_type == FILL_TYPE_SUBMESH);
		if (mesh_fill && render_path_paint_fill_pick) {
			// Pick the clicked mesh once per stroke
			render_path_paint_fill_pick   = false;
			i32 _pdirty                   = g_context->pdirty;
			g_context->tool               = TOOL_TYPE_CURSOR;
			g_context->pick_object_id     = true;
			render_path_paint_fill_object = render_path_paint_pick_object();
			if (g_context->fill_type == FILL_TYPE_SUBMESH) {
				render_path_paint_pick_fill_submesh();
			}
			g_context->pick_object_id = false;
			g_context->tool           = TOOL_TYPE_FILL;
			g_context->pdirty         = _pdirty;
			make_material_parse_paint_material(false);
			render_path_base_draw_gbuffer();
		}

		char *texpaint = string_tmp("texpaint%d", tid);
		if (g_context->tool == TOOL_TYPE_BAKE && g_context->brush_time == sys_delta()) {
			// Clear to black on bake start
			render_path_set_target(texpaint, NULL, NULL, GPU_CLEAR_COLOR, 0xff000000, 0.0);
		}

		render_path_set_target("texpaint_blend1", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
		render_path_bind_target("texpaint_blend0", "tex");
		render_path_draw_shader("Scene/copy_pass/copyR8_pass");
		bool is_mask = slot_layer_is_mask(g_context->layer);

		// Read texcoords from gbuffer
		bool read_tc = (g_context->tool == TOOL_TYPE_FILL && g_context->fill_type == FILL_TYPE_FACE) || g_context->tool == TOOL_TYPE_CLONE ||
		               g_context->tool == TOOL_TYPE_BLUR || context_is_pixel_snap();

		if (g_context->tool == TOOL_TYPE_BLUR) {
			render_path_paint_ref_snapshot(tid, is_mask);
		}

		if (g_context->tool == TOOL_TYPE_PARTICLE) {
			render_path_paint_commands_particle(tid, texpaint, is_mask);
		}
		else {
			if (is_mask) {
				i32 ptid = g_context->layer->parent->id;
				if (slot_layer_is_group(g_context->layer->parent)) { // Group mask
					for (i32 i = 0; i < slot_layer_get_children(g_context->layer->parent)->length; ++i) {
						slot_layer_t *c = slot_layer_get_children(g_context->layer->parent)->buffer[i];
						ptid            = c->id;
						break;
					}
				}
				render_path_set_target(texpaint, render_path_paint_additional(string_tmp("texpaint_nor%d", ptid), string_tmp("texpaint_pack%d", ptid)), NULL,
				                       GPU_CLEAR_NONE, 0, 0.0);
			}
			else {
				render_path_set_target(texpaint, render_path_paint_additional(string_tmp("texpaint_nor%d", tid), string_tmp("texpaint_pack%d", tid)), NULL,
				                       GPU_CLEAR_NONE, 0, 0.0);
			}
			render_path_bind_target(render_path_paint_depth(), "gbufferD");
			if (render_path_paint_uses_gbuffer0()) {
				render_path_bind_target("gbuffer0", "gbuffer0");
			}
			render_path_bind_target("texpaint_blend1", "paintmask");
			if (g_context->colorid_picked) {
				render_path_bind_target("texpaint_colorid", "texpaint_colorid");
			}
			if (read_tc) {
				render_path_bind_target("gbuffer2", "gbuffer2");
			}
			i32 sculpt_layer_count = 0;
			for (i32 i = 0; i < g_project->_->layers->length; ++i) {
				slot_layer_t *sl = g_project->_->layers->buffer[i];
				if (sl->texpaint_sculpt != NULL && slot_layer_is_visible(sl)) {
					render_path_bind_target(string_tmp("texpaint_sculpt%d", sl->id), string_tmp("texpaint_sculpt%d", sl->id));
					sculpt_layer_count++;
				}
			}
			if (sculpt_layer_count > 1) {
				render_path_bind_target("texpaint_sculpt_base", "texpaint_sculpt_base");
			}
			if (mesh_fill) {
				render_path_paint_draw_fill_object();
			}
			else {
				render_path_paint_draw_target();
			}
		}

		if (g_context->tool == TOOL_TYPE_BAKE && g_context->bake_type == BAKE_TYPE_CURVATURE && g_context->bake_curv_smooth > 0) {
			if (any_map_get(render_path_render_targets, "texpaint_blur") == NULL) {
				render_target_t *t = render_target_create();
				t->name            = "texpaint_blur";
				t->width           = math_floor(config_get_texture_res_x() * 0.95);
				t->height          = math_floor(config_get_texture_res_y() * 0.95);
				t->format          = "RGBA32";
				render_path_create_render_target(t);
			}
			i32 blurs = math_round(g_context->bake_curv_smooth);
			for (i32 i = 0; i < blurs; ++i) {
				render_path_set_target("texpaint_blur", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
				render_path_bind_target(texpaint, "tex");
				render_path_draw_shader("Scene/copy_pass/copy_pass");
				render_path_set_target(texpaint, NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
				render_path_bind_target("texpaint_blur", "tex");
				render_path_draw_shader("Scene/copy_pass/copy_pass");
			}
		}

		if (dilation) {
			render_path_paint_dilate(true, false);
		}
	}
}

void render_path_paint_use_live_layer(bool use) {
	i32 tid = g_context->layer->id;
	i32 hid = history_undo_i - 1 < 0 ? g_config->undo_steps - 1 : history_undo_i - 1;
	if (use) {
		_render_path_paint_texpaint           = any_map_get(render_path_render_targets, string_tmp("texpaint%d", tid));
		_render_path_paint_texpaint_undo      = any_map_get(render_path_render_targets, string_tmp("texpaint_undo%d", hid));
		_render_path_paint_texpaint_nor_undo  = any_map_get(render_path_render_targets, string_tmp("texpaint_nor_undo%d", hid));
		_render_path_paint_texpaint_pack_undo = any_map_get(render_path_render_targets, string_tmp("texpaint_pack_undo%d", hid));
		_render_path_paint_texpaint_nor       = any_map_get(render_path_render_targets, string_tmp("texpaint_nor%d", tid));
		_render_path_paint_texpaint_pack      = any_map_get(render_path_render_targets, string_tmp("texpaint_pack%d", tid));
		any_map_set(render_path_render_targets, string("texpaint_undo%d", hid), any_map_get(render_path_render_targets, string_tmp("texpaint%d", tid)));
		any_map_set(render_path_render_targets, string("texpaint%d", tid), any_map_get(render_path_render_targets, "texpaint_live"));
		if (slot_layer_is_layer(g_context->layer)) {
			any_map_set(render_path_render_targets, string("texpaint_nor_undo%d", hid),
			            any_map_get(render_path_render_targets, string_tmp("texpaint_nor%d", tid)));
			any_map_set(render_path_render_targets, string("texpaint_pack_undo%d", hid),
			            any_map_get(render_path_render_targets, string_tmp("texpaint_pack%d", tid)));
			any_map_set(render_path_render_targets, string("texpaint_nor%d", tid), any_map_get(render_path_render_targets, "texpaint_nor_live"));
			any_map_set(render_path_render_targets, string("texpaint_pack%d", tid), any_map_get(render_path_render_targets, "texpaint_pack_live"));
		}
	}
	else {
		any_map_set(render_path_render_targets, string("texpaint%d", tid), _render_path_paint_texpaint);
		any_map_set(render_path_render_targets, string("texpaint_undo%d", hid), _render_path_paint_texpaint_undo);
		if (slot_layer_is_layer(g_context->layer)) {
			any_map_set(render_path_render_targets, string("texpaint_nor_undo%d", hid), _render_path_paint_texpaint_nor_undo);
			any_map_set(render_path_render_targets, string("texpaint_pack_undo%d", hid), _render_path_paint_texpaint_pack_undo);
			any_map_set(render_path_render_targets, string("texpaint_nor%d", tid), _render_path_paint_texpaint_nor);
			any_map_set(render_path_render_targets, string("texpaint_pack%d", tid), _render_path_paint_texpaint_pack);
		}
	}
	render_path_paint_live_layer_locked = use;
}

void render_path_paint_commands_symmetry() {
	if (!g_context->sym_x && !g_context->sym_y && !g_context->sym_z) {
		return;
	}
	g_context->ddirty = 2;
	for (i32 i = 1; i < 8; ++i) {
		bool x = (i & 1) != 0;
		bool y = (i & 2) != 0;
		bool z = (i & 4) != 0;
		if ((x && !g_context->sym_x) || (y && !g_context->sym_y) || (z && !g_context->sym_z)) {
			continue;
		}
		render_path_paint_mirror = (vec4_t){x ? -1.0 : 1.0, y ? -1.0 : 1.0, z ? -1.0 : 1.0, 1.0};
		render_path_paint_commands_paint(false);
	}
	render_path_paint_mirror = (vec4_t){1.0, 1.0, 1.0, 1.0};
}

void render_path_paint_commands_live_brush() {
	tool_type_t tool = g_context->tool;
	if (tool != TOOL_TYPE_BRUSH && tool != TOOL_TYPE_ERASER && tool != TOOL_TYPE_CLONE && tool != TOOL_TYPE_DECAL && tool != TOOL_TYPE_TEXT &&
	    tool != TOOL_TYPE_BLUR) {
		return;
	}

	if (render_path_paint_live_layer_locked) {
		return;
	}

	if (render_path_paint_live_layer == NULL) {
		render_path_paint_live_layer = slot_layer_create("_live", LAYER_SLOT_TYPE_LAYER, NULL);
	}

	i32 tid = g_context->layer->id;
	if (slot_layer_is_mask(g_context->layer)) {
		render_path_set_target("texpaint_live", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
		render_path_bind_target(string_tmp("texpaint%d", tid), "tex");
		render_path_draw_shader("Scene/copy_pass/copy_pass");
	}
	else {
		string_array_t *additional = any_array_create_from_raw(
		    (void *[]){
		        "texpaint_nor_live",
		        "texpaint_pack_live",
		    },
		    2);
		render_path_set_target("texpaint_live", additional, NULL, GPU_CLEAR_NONE, 0, 0.0);
		render_path_bind_target(string_tmp("texpaint%d", tid), "tex0");
		render_path_bind_target(string_tmp("texpaint_nor%d", tid), "tex1");
		render_path_bind_target(string_tmp("texpaint_pack%d", tid), "tex2");
		render_path_draw_shader("Scene/copy_mrt3_pass/copy_mrt3_pass");
	}

	render_path_paint_use_live_layer(true);

	render_path_paint_live_layer_drawn = 2;

	ui_view2d_hwnd->redraws     = 2;
	f32 _x                      = g_context->paint_vec.x;
	f32 _y                      = g_context->paint_vec.y;
	f32 _last_x                 = g_context->last_paint_vec_x;
	f32 _last_y                 = g_context->last_paint_vec_y;
	i32 _pdirty                 = g_context->pdirty;
	g_context->last_paint_vec_x = g_context->paint_vec.x;
	g_context->last_paint_vec_y = g_context->paint_vec.y;
	if (keymap_shortcut(any_map_get(g_keymap, "brush_ruler"), SHORTCUT_TYPE_STARTED)) {
		g_context->last_paint_vec_x = g_context->last_paint_x;
		g_context->last_paint_vec_y = g_context->last_paint_y;
	}
	g_context->pdirty = 2;

	render_path_paint_commands_symmetry();
	render_path_paint_commands_paint(true);

	render_path_paint_use_live_layer(false);

	g_context->paint_vec.x       = _x;
	g_context->paint_vec.y       = _y;
	g_context->last_paint_vec_x  = _last_x;
	g_context->last_paint_vec_y  = _last_y;
	g_context->pdirty            = _pdirty;
	g_context->brush_blend_dirty = true;
}

void render_path_paint_draw_cursor(f32 mx, f32 my, f32 radius, f32 tint_r, f32 tint_g, f32 tint_b) {
	mesh_object_t *plane = scene_get_child(".Plane")->ext;
	mesh_data_t   *geom  = plane->data;

	gpu_vertex_textures = true;
	render_path_set_target("", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	gpu_set_pipeline(pipes_cursor);
	render_target_t *rt   = any_map_get(render_path_render_targets, render_path_paint_depth());
	gpu_texture_t   *main = rt->_image;
	gpu_set_texture(pipes_cursor_gbufferd, main);
	gpu_set_float2(pipes_cursor_mouse, mx, my);
	gpu_set_float2(pipes_cursor_tex_step, 1 / (float)main->width, 1 / (float)main->height);
	gpu_set_float(pipes_cursor_radius, radius);
	vec4_t right = vec4_norm(camera_object_right_world(scene_camera));
	gpu_set_float3(pipes_cursor_camera_right, right.x, right.y, right.z);
	gpu_set_float3(pipes_cursor_tint, tint_r, tint_g, tint_b);
	vec4_t up = vec4_norm(camera_object_up_world(scene_camera));
	gpu_set_float3(pipes_cursor_camera_up, up.x, up.y, up.z);
	gpu_set_float(pipes_cursor_camera_align, context_is_brush_camera_align() ? 1.0f : 0.0f);
	gpu_set_mat4(pipes_cursor_vp, scene_camera->vp);
	mat4_t inv_vp = mat4_inv(scene_camera->vp);
	gpu_set_mat4(pipes_cursor_inv_vp, inv_vp);
	gpu_set_vertex_buffer(geom->_->vertex_buffer);
	gpu_set_index_buffer(geom->_->index_buffer);
	gpu_draw();
	render_path_end();
}

void render_path_paint_draw_cursor_decal(f32 mx, f32 my, f32 radius, f32 opacity_scale, gpu_texture_t *image) {
	if (image == NULL) {
		return;
	}

	mesh_object_t *plane = scene_get_child(".Plane")->ext;
	mesh_data_t   *geom  = plane->data;

	// Prevent cursor jumping constantly if randomness is used in brush nodes
	f32 brush_nodes_opacity = g_context->brush_nodes_opacity;
	f32 brush_nodes_angle   = g_context->brush_nodes_angle;
	if (g_context->brush_nodes_uses_random) {
		brush_nodes_opacity = 1.0;
		brush_nodes_angle   = 0.0;
	}

	gpu_vertex_textures = true;
	render_path_set_target("", NULL, NULL, GPU_CLEAR_NONE, 0, 0.0);
	gpu_set_pipeline(pipes_cursor_decal);
	render_target_t *rt   = any_map_get(render_path_render_targets, render_path_paint_depth());
	gpu_texture_t   *main = rt->_image;
	gpu_set_texture(pipes_cursor_decal_gbufferd, main);
	gpu_set_texture(pipes_cursor_decal_texdecal, image);
	render_target_t *gbuffer0_rt = any_map_get(render_path_render_targets, "gbuffer0");
	gpu_set_texture(pipes_cursor_decal_gbuffer0, gbuffer0_rt->_image);
	gpu_set_float2(pipes_cursor_decal_mouse, mx, my);
	gpu_set_float2(pipes_cursor_decal_tex_step, 1 / (float)main->width, 1 / (float)main->height);
	gpu_set_float(pipes_cursor_decal_radius, radius);
	vec4_t right = vec4_norm(camera_object_right_world(scene_camera));
	gpu_set_float3(pipes_cursor_decal_camera_right, right.x, right.y, right.z);
	vec4_t up = vec4_norm(camera_object_up_world(scene_camera));
	gpu_set_float3(pipes_cursor_decal_camera_up, up.x, up.y, up.z);
	gpu_set_float(pipes_cursor_decal_camera_align, context_is_brush_camera_align() ? 1.0f : 0.0f);
	f32 opacity = math_max(0.0, math_min(1.0, g_context->brush_opacity * brush_nodes_opacity * opacity_scale));
	gpu_set_float(pipes_cursor_decal_opacity, opacity);
	f32 angle = (g_context->brush_angle + brush_nodes_angle) * (math_pi() / 180.0);
	gpu_set_float2(pipes_cursor_decal_angle, math_cos(angle), math_sin(angle));
	gpu_set_float(pipes_cursor_decal_scale_x, g_context->brush_scale_x);
	gpu_set_mat4(pipes_cursor_decal_vp, scene_camera->vp);
	mat4_t inv_vp = mat4_inv(scene_camera->vp);
	gpu_set_mat4(pipes_cursor_decal_inv_vp, inv_vp);
	gpu_set_vertex_buffer(geom->_->vertex_buffer);
	gpu_set_index_buffer(geom->_->index_buffer);
	gpu_draw();
	render_path_end();
}

void render_path_paint_commands_cursor() {
	bool        decal_mask = context_is_decal_mask();
	tool_type_t tool       = g_context->tool;
	if (tool >= TOOL_TYPE_PLUGIN) {
		if (base_ui_enabled && !base_is_dragging && !base_paint_in_2d()) {
			render_path_paint_draw_cursor(g_context->paint_vec.x, 1.0 - g_context->paint_vec.y, g_context->brush_radius / 3.4, 1.0, 1.0, 1.0);
		}
		return;
	}
	if (tool != TOOL_TYPE_BRUSH && tool != TOOL_TYPE_ERASER && tool != TOOL_TYPE_CLONE && tool != TOOL_TYPE_BLUR && tool != TOOL_TYPE_PARTICLE &&
	    !context_is_decal() && !decal_mask) {
		return;
	}

	bool fill_layer  = g_context->layer->fill_material != NULL;
	bool group_layer = slot_layer_is_group(g_context->layer);
	if (!base_ui_enabled || base_is_dragging || fill_layer || group_layer) {
		return;
	}

	// Paint coordinates point into the 2D view, it draws its own cursor
	if (base_paint_in_2d()) {
		return;
	}

	f32 mx = g_context->paint_vec.x;
	f32 my = 1.0 - g_context->paint_vec.y;

	// Prevent cursor jumping constantly if randomness is used in brush nodes
	f32 brush_nodes_radius = g_context->brush_nodes_radius;
	if (g_context->brush_nodes_uses_random) {
		brush_nodes_radius = 1.0;
	}

	if (context_is_decal()) {
		f32            scale2d = (900 / (f32)base_h()) * g_config->window_scale;
		f32            radius  = brush_nodes_radius * g_context->brush_radius / 15.0 * scale2d * 2.0;
		f32            cmx     = decal_mask ? g_context->decal_x : mx;
		f32            cmy     = decal_mask ? 1.0f - g_context->decal_y : my;
		gpu_texture_t *image   = g_context->decal_image;
		render_path_paint_draw_cursor_decal(cmx, cmy, radius, decal_mask ? 0.3f : 0.9f, image);
		if (decal_mask) {
			render_path_paint_draw_cursor(mx, my, brush_nodes_radius * g_context->brush_decal_mask_radius / 3.4, 1.0, 1.0, 1.0);
		}
		return;
	}

	f32 radius = decal_mask ? g_context->brush_decal_mask_radius : g_context->brush_radius;
	render_path_paint_draw_cursor(mx, my, brush_nodes_radius * radius / 3.4, 1.0, 1.0, 1.0);
}

bool render_path_paint_paint_enabled() {
	if (args_player) {
		return false;
	}

	if (g_context->tool >= TOOL_TYPE_PLUGIN) {
		return false; // Plugin tools handle the strokes themselves
	}

	if (g_context->tool == TOOL_TYPE_BAKE) {
		return true;
	}

	if (g_context->tool == TOOL_TYPE_CURSOR) {
		return true;
	}

	bool fill_layer  = g_context->layer->fill_material != NULL && g_context->tool != TOOL_TYPE_PICKER && g_context->tool != TOOL_TYPE_MATERIAL &&
	                   g_context->tool != TOOL_TYPE_COLORID;
	bool group_layer = slot_layer_is_group(g_context->layer);

	// Skip paint if material references this layer and wants to paint into it at the same time
	bool               self_in_material = false;
	i32                layer_i          = array_index_of(g_project->_->layers, g_context->layer);
	ui_node_t_array_t *nodes            = g_context->material->canvas->nodes;
	for (i32 i = 0; i < nodes->length; ++i) {
		ui_node_t *n = nodes->buffer[i];
		if (string_equals(n->type, "LAYER") && (i32)n->buttons->buffer[0]->default_value->buffer[0] == layer_i) {
			self_in_material = true;
			break;
		}
	}

	return !fill_layer && !group_layer && !g_context->foreground_event && !self_in_material;
}

void render_path_paint_begin() {
	if (render_path_paint_live_layer_drawn > 0) {
		render_path_paint_live_layer_drawn--;
	}

	if (g_context->layer->texpaint_sculpt != NULL) {
		render_path_sculpt_begin();
		return;
	}

	if (!render_path_paint_dilated && g_context->pdirty <= 0) {
		render_path_paint_dilate(false, true);
		render_path_paint_dilated = true;
	}

	if (!render_path_paint_paint_enabled()) {
		return;
	}

	render_path_paint_push_undo_last = history_push_undo;

	if (history_push_undo && history_undo_layers != NULL) {
		history_paint();
		if (g_context->tool == TOOL_TYPE_CLONE && g_context->clone_layers == CLONE_LAYERS_VISIBLE) {
			render_path_paint_clone_snapshot();
		}
	}

	if (g_context->paint2d) {
		render_path_paint_set_plane_mesh();
	}

	if (g_config->brush_live && g_context->pdirty <= 0 && g_context->ddirty <= 0 && g_context->brush_time == 0) {
		// Depth is unchanged, draw before gbuffer gets updated
		render_path_paint_commands_live_brush();
	}
}

void render_path_paint_end() {
	g_context->ddirty--;

	g_context->last_paint_vec_x = g_context->paint_vec.x;
	g_context->last_paint_vec_y = g_context->paint_vec.y;

	if (!render_path_paint_paint_enabled()) {
		return;
	}

	if (g_context->pdirty > 0) {
		layers_update_linked_layers();
	}

	g_context->pdirty--;
}

static void render_path_paint_commands_low_poly() {
	mesh_object_t *merged = g_context->merged_object;
	if (merged == NULL || !merged->base->visible) {
		render_path_paint_commands_paint(true);
		return;
	}
	mesh_object_t *high_poly = g_project->_->paint_objects->buffer[g_context->bake_high_poly];
	i32            last      = -1;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *p = g_project->_->paint_objects->buffer[i];
		if (p != high_poly && p->base->visible) {
			last = i;
		}
	}
	if (last < 0) { // The high poly is the only mesh, it bakes onto itself
		render_path_paint_commands_paint(true);
		return;
	}
	mesh_object_t *_paint_object = g_context->paint_object;
	merged->base->visible        = false;
	for (i32 i = 0; i <= last; ++i) {
		mesh_object_t *p = g_project->_->paint_objects->buffer[i];
		if (p != high_poly && p->base->visible) {
			context_select_paint_object(p);
			render_path_paint_commands_paint(i == last); // Dilate once all objects are drawn
		}
	}
	merged->base->visible = true;
	context_select_paint_object(_paint_object);
}

void _render_path_paint_final() {
	g_context->bake_type = _render_path_paint_bake_type;
	make_material_parse_paint_material(false);
	g_context->pdirty = 1;
	render_path_paint_commands_low_poly();
	g_context->pdirty        = 0;
	render_path_paint_baking = false;
}

void _render_path_paint_deriv_on_next_frame(void *_) {
	_render_path_paint_final();
}

void _render_path_paint_deriv() {
	g_context->bake_type = BAKE_TYPE_HEIGHT;
	make_material_parse_paint_material(false);
	g_context->pdirty = 1;
	render_path_paint_commands_low_poly();
	g_context->pdirty = 0;
	if (render_path_paint_push_undo_last) {
		history_paint();
	}
	sys_notify_on_next_frame(&_render_path_paint_deriv_on_next_frame, NULL);
}

bool render_path_paint_is_rt_bake() {
	return (g_context->bake_type == BAKE_TYPE_OCCLUSION || g_context->bake_type == BAKE_TYPE_LIGHTMAP || g_context->bake_type == BAKE_TYPE_BENT_NORMAL ||
	        g_context->bake_type == BAKE_TYPE_THICKNESS);
}

void render_path_paint_draw_bake(void *_) {
	_render_path_paint_final();
}

void render_path_paint_draw_bake_derivative(void *_) {
	_render_path_paint_deriv();
}

void render_path_paint_clear_blend() {
	if (g_context->brush_blend_dirty) {
		g_context->brush_blend_dirty = false;
		render_path_set_target("texpaint_blend0", NULL, NULL, GPU_CLEAR_COLOR, 0x00000000, 0.0);
		render_path_set_target("texpaint_blend1", NULL, NULL, GPU_CLEAR_COLOR, 0x00000000, 0.0);
		render_path_end();
	}
}

void render_path_paint_draw() {
	if (!render_path_paint_paint_enabled()) {
		return;
	}

	if (g_config->brush_live && g_context->pdirty <= 0 && g_context->ddirty > 0 && g_context->brush_time == 0) {
		// gbuffer has been updated now but brush will lag 1 frame
		render_path_paint_commands_live_brush();
	}

	if (history_undo_layers != NULL) {
		render_path_paint_commands_symmetry();

		if (g_context->pdirty > 0) {
			render_path_paint_dilated = false;
		}

		if (g_context->tool == TOOL_TYPE_BAKE) {
			if (g_context->bake_type == BAKE_TYPE_NORMAL || g_context->bake_type == BAKE_TYPE_HEIGHT || g_context->bake_type == BAKE_TYPE_DERIVATIVE) {
				if (!render_path_paint_baking && g_context->pdirty > 0) {

					render_path_paint_baking     = true;
					_render_path_paint_bake_type = g_context->bake_type;
					g_context->bake_type = g_context->bake_type == BAKE_TYPE_NORMAL ? BAKE_TYPE_NORMAL_OBJECT : BAKE_TYPE_POSITION; // Bake high poly data
					make_material_parse_paint_material(false);
					mesh_object_t *_paint_object = g_context->paint_object;
					mesh_object_t *high_poly     = g_project->_->paint_objects->buffer[g_context->bake_high_poly];
					bool           _visible      = high_poly->base->visible;
					mesh_object_t *merged        = g_context->merged_object;
					bool           _merged       = merged != NULL && merged->base->visible;
					high_poly->base->visible     = true;
					if (_merged) {
						merged->base->visible = false; // Draw the high poly alone
					}
					context_select_paint_object(high_poly);
					render_path_paint_commands_paint(true);
					high_poly->base->visible = _visible;
					if (_merged) {
						merged->base->visible = true;
					}
					if (render_path_paint_push_undo_last) {
						history_paint();
					}
					context_select_paint_object(_paint_object);

					if (g_context->bake_type == BAKE_TYPE_DERIVATIVE) {
						sys_notify_on_next_frame(&render_path_paint_draw_bake_derivative, NULL);
					}
					else {
						sys_notify_on_next_frame(&render_path_paint_draw_bake, NULL);
					}
				}
			}
			else if (g_context->bake_type == BAKE_TYPE_OBJECTID) {
				i32            _layer_filter = g_context->layer_filter;
				mesh_object_t *_paint_object = g_context->paint_object;
				bool           is_merged     = g_context->merged_object != NULL;
				bool           _visible      = is_merged && g_context->merged_object->base->visible;
				g_context->layer_filter      = 1;
				if (is_merged) {
					g_context->merged_object->base->visible = false;
				}

				for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
					mesh_object_t *p = g_project->_->paint_objects->buffer[i];
					context_select_paint_object(p);
					render_path_paint_commands_paint(true);
				}

				g_context->layer_filter = _layer_filter;
				context_select_paint_object(_paint_object);
				if (is_merged)
					g_context->merged_object->base->visible = _visible;
			}
			else if (render_path_paint_is_rt_bake()) {
				bool dispatched = false;
				if (!render_path_raytrace_bake_lightmap_busy()) {
					dispatched = render_path_raytrace_bake_commands(make_material_parse_paint_material);
					render_path_paint_dilate(true, false);
				}
				// The raytrace setup frame and frames waiting on a lightmap bake trace no rays, keep their sample
				if (!dispatched && g_context->pdirty > 0) {
					g_context->pdirty++;
				}
			}
			else {
				render_path_paint_commands_paint(true);
			}
		}
		else { // Paint
			render_path_paint_commands_paint(true);
		}
	}

	render_path_paint_clear_blend();

	if (g_context->paint2d) {
		render_path_paint_restore_plane_mesh();
	}
}

void render_path_paint_set_plane_mesh() {
	g_context->paint2d_view    = true;
	render_path_paint_painto   = g_context->paint_object;
	render_path_paint_visibles = u8_array_create_from_raw((u8[]){}, 0);
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		mesh_object_t *p = g_project->_->paint_objects->buffer[i];
		u8_array_push(render_path_paint_visibles, p->base->visible);
		p->base->visible = false;
	}
	if (g_context->merged_object != NULL) {
		render_path_paint_merged_object_visible = g_context->merged_object->base->visible;
		g_context->merged_object->base->visible = false;
	}

	// Camera looks down at the layer plane, the ortho bounds place the plane where the 2D view shows the texture
	camera_object_t *cam          = scene_camera;
	g_context->saved_camera       = cam->base->transform->local;
	render_path_paint_saved_ortho = cam->data->ortho;
	transform_set_matrix(cam->base->transform, mat4_translate(mat4_identity(), 0, 0, 1));
	f32 ratio = config_get_texture_res_y() / (float)config_get_texture_res_x();
	f32 tx, ty, tw, th;
	ui_view2d_tex_rect(ratio, &tx, &ty, &tw, &th);
	f32                 s     = ui_view2d_world_scale();
	f32                 cx    = tx + tw / 2.0;
	f32                 cy    = ty + th / 2.0 - ui_view2d_top();
	static f32_array_t *ortho = NULL;
	if (ortho == NULL) {
		ortho = f32_array_create(4);
	}
	ortho->buffer[0] = -cx / s;
	ortho->buffer[1] = (base_w() - cx) / s;
	ortho->buffer[2] = -(base_h() - cy) / s;
	ortho->buffer[3] = cy / s;
	cam->data->ortho = ortho;
	camera_object_build_proj(cam, -1.0);
	camera_object_build_mat(cam);

	bool tiled = ui_view2d_tiled_show;
	if (tiled && scene_get_child(".PlaneTiled") == NULL) {
		// 3x3 planes
		i16_array_t *posa = i16_array_create_from_raw(
		    (i16[]){
		        32767,  0, -32767, 0, 10922,  0, -10922, 0, 10922,  0, -32767, 0, 10922,  0, -10922, 0, -10922, 0, 10922,  0, -10922, 0, -10922, 0,
		        -10922, 0, 10922,  0, -32767, 0, 32767,  0, -32767, 0, 10922,  0, 10922,  0, 10922,  0, -10922, 0, 32767,  0, -10922, 0, 10922,  0,
		        32767,  0, 10922,  0, 10922,  0, 32767,  0, 10922,  0, 10922,  0, -10922, 0, -10922, 0, -32767, 0, 10922,  0, -32767, 0, -10922, 0,
		        32767,  0, -10922, 0, 10922,  0, 10922,  0, 10922,  0, -10922, 0, -10922, 0, -32767, 0, -32767, 0, -10922, 0, -32767, 0, -32767, 0,
		        10922,  0, -32767, 0, -10922, 0, -10922, 0, -10922, 0, -32767, 0, 32767,  0, -32767, 0, 32767,  0, -10922, 0, 10922,  0, -10922, 0,
		        10922,  0, -10922, 0, 10922,  0, 10922,  0, -10922, 0, 10922,  0, -10922, 0, 10922,  0, -10922, 0, 32767,  0, -32767, 0, 32767,  0,
		        10922,  0, 10922,  0, 10922,  0, 32767,  0, -10922, 0, 32767,  0, 32767,  0, 10922,  0, 32767,  0, 32767,  0, 10922,  0, 32767,  0,
		        -10922, 0, -10922, 0, -10922, 0, 10922,  0, -32767, 0, 10922,  0, 32767,  0, -10922, 0, 32767,  0, 10922,  0, 10922,  0, 10922,  0,
		        -10922, 0, -32767, 0, -10922, 0, -10922, 0, -32767, 0, -10922, 0, 10922,  0, -32767, 0, 10922,  0, -10922, 0, -10922, 0, -10922, 0,
		    },
		    216);
		i16_array_t *nora = i16_array_create_from_raw(
		    (i16[]){
		        0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767,
		        0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767,
		        0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767,
		        0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767,
		        0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767, 0, -32767,
		    },
		    108);
		i16_array_t *texa = i16_array_create_from_raw(
		    (i16[]){
		        32767, 32767, 0,     0, 0, 32767, 32767, 32767, 0,     0, 0, 32767, 32767, 32767, 0,     0, 0, 32767, 32767, 32767, 0,     0, 0, 32767,
		        32767, 32767, 0,     0, 0, 32767, 32767, 32767, 0,     0, 0, 32767, 32767, 32767, 0,     0, 0, 32767, 32767, 32767, 0,     0, 0, 32767,
		        32767, 32767, 0,     0, 0, 32767, 32767, 32767, 32767, 0, 0, 0,     32767, 32767, 32767, 0, 0, 0,     32767, 32767, 32767, 0, 0, 0,
		        32767, 32767, 32767, 0, 0, 0,     32767, 32767, 32767, 0, 0, 0,     32767, 32767, 32767, 0, 0, 0,     32767, 32767, 32767, 0, 0, 0,
		        32767, 32767, 32767, 0, 0, 0,     32767, 32767, 32767, 0, 0, 0,
		    },
		    108);
		u32_array_t *inda = u32_array_create_from_raw(
		    (u32[]){
		        0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
		        27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53,
		    },
		    54);
		mesh_data_t *raw   = calloc(1, sizeof(mesh_data_t));
		raw->name          = ".PlaneTiled";
		raw->vertex_arrays = any_array_create_from_raw(
		    (void *[]){
		        vertex_array_create("pos", "short4norm", i16_array_create_from_array(posa)),
		        vertex_array_create("nor", "short2norm", i16_array_create_from_array(nora)),
		        vertex_array_create("tex", "short2norm", i16_array_create_from_array(texa)),
		    },
		    3);
		raw->index_array        = u32_array_create_from_array(inda);
		raw->scale_pos          = 1.5;
		raw->scale_tex          = 1.0;
		mesh_data_t   *md       = mesh_data_create(raw);
		mesh_object_t *mo       = scene_get_child(".Plane")->ext;
		shader_data_t *material = mo->material;
		mesh_object_t *o        = scene_add_mesh_object(md, material, NULL);
		o->base->name           = ".PlaneTiled";
	}

	render_path_paint_planeo = scene_get_child(tiled ? ".PlaneTiled" : ".Plane")->ext;

	render_path_paint_planeo->base->visible          = true;
	g_context->paint_object                          = render_path_paint_planeo;
	render_path_paint_planeo->base->transform->loc   = (vec4_t){0.0, 0.0, 0.0, 1.0};
	render_path_paint_planeo->base->transform->rot   = quat_from_euler(-math_pi() / 2.0, 0, 0);
	render_path_paint_planeo->base->transform->scale = (vec4_t){2.0, 1.0, 2.0 * ratio, 1.0};
	transform_build_matrix(render_path_paint_planeo->base->transform);
}

void render_path_paint_restore_plane_mesh() {
	g_context->paint2d_view                 = false;
	render_path_paint_planeo->base->visible = false;
	for (i32 i = 0; i < g_project->_->paint_objects->length; ++i) {
		g_project->_->paint_objects->buffer[i]->base->visible = render_path_paint_visibles->buffer[i];
	}
	if (g_context->merged_object != NULL) {
		g_context->merged_object->base->visible = render_path_paint_merged_object_visible;
	}
	g_context->paint_object = render_path_paint_painto;
	transform_set_matrix(scene_camera->base->transform, g_context->saved_camera);
	scene_camera->data->ortho = render_path_paint_saved_ortho;
	camera_object_build_proj(scene_camera, -1.0);
	camera_object_build_mat(scene_camera);
	g_context->ddirty = 2;

	render_path_base_draw_gbuffer();
}

void render_path_paint_bind_layers() {
	bool is_live          = g_config->brush_live && render_path_paint_live_layer_drawn > 0;
	bool is_material_tool = g_context->tool == TOOL_TYPE_MATERIAL;
	if (is_live || is_material_tool) {
		render_path_paint_use_live_layer(true);
	}

	for (i32 i = 0; i < g_project->_->layers->length; ++i) {
		slot_layer_t *l = g_project->_->layers->buffer[i];
		char         *n = string_tmp("texpaint%d", l->id);
		render_path_bind_target(n, n);

		if (slot_layer_is_layer(l)) {
			n = string_tmp("texpaint_nor%d", l->id);
			render_path_bind_target(n, n);
			n = string_tmp("texpaint_pack%d", l->id);
			render_path_bind_target(n, n);
		}

		if (l->texpaint_sculpt != NULL) {
			n = string_tmp("texpaint_sculpt%d", l->id);
			render_path_bind_target(n, n);
		}
	}

	if (g_context->colorid_viewport_mask) {
		render_path_bind_target("texpaint_colorid", "texpaint_colorid");
	}
}

void render_path_paint_unbind_layers() {
	bool is_live          = g_config->brush_live && render_path_paint_live_layer_drawn > 0;
	bool is_material_tool = g_context->tool == TOOL_TYPE_MATERIAL;
	if (is_live || is_material_tool) {
		render_path_paint_use_live_layer(false);
	}
}

static gpu_compute_pipeline_t render_path_paint_dilate_index_pipe;
static gpu_compute_pipeline_t render_path_paint_dilate_pipes[2]; // Indexed by the layer format
static gpu_compute_pipeline_t render_path_paint_dilate_copy_pipes[2];
static bool                   render_path_paint_dilate_ready         = false;
static bool                   render_path_paint_dilate_loaded[2]     = {false, false}; // Per layer format
static gpu_texture_t         *render_path_paint_dilate_index         = NULL;
static i32                    render_path_paint_dilate_index_version = -1;
static i32                    render_path_paint_dilate_index_radius  = -1;
static gpu_texture_t         *render_path_paint_dilate_temp          = NULL; // For masks in 16 bit projects

static void render_path_paint_dilate_load_pipeline(gpu_compute_pipeline_t *pipe, char *name) {
	char     *file   = string_tmp("%s%s", name, sys_shader_ext());
	buffer_t *shader = data_get_blob(file);
	if (shader == NULL || !gpu_compute_pipeline_init(pipe, shader->buffer, shader->length)) {
		iron_error("Could not load compute shader %s", file);
	}
}

static void render_path_paint_dilate_load(gpu_texture_format_t format) {
	if (!render_path_paint_dilate_loaded[format]) {
		char *formats[] = {"rgba32", "rgba64"};
		render_path_paint_dilate_load_pipeline(&render_path_paint_dilate_pipes[format], string_tmp("dilate_%s", formats[format]));
		render_path_paint_dilate_load_pipeline(&render_path_paint_dilate_copy_pipes[format], string_tmp("dilate_copy_%s", formats[format]));
		render_path_paint_dilate_loaded[format] = true;
	}
}

void render_path_paint_dilate_init() {
	render_path_paint_dilate_load_pipeline(&render_path_paint_dilate_index_pipe, "dilate_index");
	render_path_paint_dilate_load(g_context->layer->texpaint->format);
	render_path_paint_dilate_ready = true;
}

static void render_path_paint_dilate_update_index() {
	gpu_texture_t *map = util_uv_dilatemap;
	if (render_path_paint_dilate_index != NULL &&
	    (render_path_paint_dilate_index->width != map->width || render_path_paint_dilate_index->height != map->height)) {
		gpu_delete_texture(render_path_paint_dilate_index);
		render_path_paint_dilate_index = NULL;
	}
	if (render_path_paint_dilate_index == NULL) {
		render_path_paint_dilate_index         = gpu_create_render_target(map->width, map->height, GPU_TEXTURE_FORMAT_R32);
		render_path_paint_dilate_index_version = -1;
	}
	if (render_path_paint_dilate_index_version == util_uv_dilatemap_version && render_path_paint_dilate_index_radius == g_config->dilate_radius) {
		return;
	}
	render_path_paint_dilate_index_version = util_uv_dilatemap_version;
	render_path_paint_dilate_index_radius  = g_config->dilate_radius;

	f32 params[4] = {(f32)g_config->dilate_radius, 0.0, 0.0, 0.0};
	gpu_compute_set_pipeline(&render_path_paint_dilate_index_pipe);
	gpu_compute_set_texture(0, render_path_paint_dilate_index);
	gpu_compute_set_texture(1, map);
	gpu_compute_set_constants(params, sizeof(params));
	gpu_compute_dispatch(map->width, map->height);
}

static gpu_texture_t *render_path_paint_dilate_get_temp(gpu_texture_t *t) {
	gpu_texture_t *temp = ((render_target_t *)any_map_get(render_path_render_targets, "temptex0"))->_image;
	if (temp->format == t->format) {
		return temp;
	}
	if (render_path_paint_dilate_temp != NULL && (render_path_paint_dilate_temp->width != t->width || render_path_paint_dilate_temp->height != t->height ||
	                                              render_path_paint_dilate_temp->format != t->format)) {
		gpu_delete_texture(render_path_paint_dilate_temp);
		render_path_paint_dilate_temp = NULL;
	}
	if (render_path_paint_dilate_temp == NULL) {
		render_path_paint_dilate_temp = gpu_create_render_target(t->width, t->height, t->format);
	}
	return render_path_paint_dilate_temp;
}

static void render_path_paint_dilate_compute(char *target) {
	gpu_texture_t       *t      = ((render_target_t *)any_map_get(render_path_render_targets, target))->_image;
	gpu_texture_t       *temp   = render_path_paint_dilate_get_temp(t);
	gpu_texture_format_t format = t->format;
	render_path_paint_dilate_load(format);

	gpu_compute_set_pipeline(&render_path_paint_dilate_pipes[format]);
	gpu_compute_set_texture(0, temp);
	gpu_compute_set_texture(1, t);
	gpu_compute_set_texture(2, render_path_paint_dilate_index);
	gpu_compute_dispatch(t->width, t->height);

	gpu_compute_set_pipeline(&render_path_paint_dilate_copy_pipes[format]);
	gpu_compute_set_texture(0, t);
	gpu_compute_set_texture(1, render_path_paint_dilate_index);
	gpu_compute_set_texture(2, temp);
	gpu_compute_dispatch(t->width, t->height);
}

void render_path_paint_dilate(bool base, bool nor_pack) {
	if (g_config->dilate_radius > 0 && !g_context->paint2d) {
		util_uv_cache_dilate_map();
		layers_make_temp_img();
		i32 tid = g_context->layer->id;

		// Compute runs between render passes
		if (_render_path_current_image != NULL) {
			render_path_end();
		}
		if (gpu_in_use || !render_path_paint_dilate_ready) {
			return;
		}
		render_path_paint_dilate_update_index();
		if (base) {
			render_path_paint_dilate_compute(string_tmp("texpaint%d", tid));
		}
		if (nor_pack && !slot_layer_is_mask(g_context->layer)) {
			render_path_paint_dilate_compute(string_tmp("texpaint_nor%d", tid));
			render_path_paint_dilate_compute(string_tmp("texpaint_pack%d", tid));
		}
	}
}
